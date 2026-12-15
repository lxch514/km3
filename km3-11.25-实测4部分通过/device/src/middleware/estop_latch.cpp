#include "km3/middleware/estop_latch.hpp"
#include "km3/clock.hpp"
#include "km3/json_protocol.hpp"
#include <cerrno>
#include <fcntl.h>
#include <filesystem>
#include <nlohmann/json.hpp>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>
namespace km3::middleware {
namespace {
bool WriteAll(int fd, const std::string& bytes) {
    size_t n = 0;
    while (n < bytes.size()) {
        const auto count = ::write(fd, bytes.data() + n, bytes.size() - n);
        if (count < 0 && errno == EINTR)
            continue;
        if (count <= 0)
            return false;
        n += static_cast<size_t>(count);
    }
    return true;
}
bool PrivateFile(int fd, unsigned owner) {
    struct stat st {};
    return fd >= 0 && ::fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && st.st_uid == owner &&
           !(st.st_mode & 077) && st.st_nlink == 1 && st.st_size <= 65536;
}
}  // namespace
EstopLatch::EstopLatch(std::string path) : path_(std::move(path)) {}
EstopLatch::~EstopLatch() {
    if (operation_lock_ >= 0)
        ::close(operation_lock_);
    if (lock_ >= 0)
        ::close(lock_);
    if (directory_ >= 0)
        ::close(directory_);
}
Status EstopLatch::Directory() {
    if (directory_ >= 0)
        return Status::Ok();
    const std::filesystem::path file(path_);
    if (!file.is_absolute() || file.lexically_normal() != file || file.filename().empty())
        return Status(ErrorCode::EInvalidConfig);
    // Traverse pinned descriptors; reject symlinks at EVERY path component.
    int fd = ::open("/", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    for (const auto& component : file.parent_path().relative_path()) {
        const int next =
            ::openat(fd, component.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
        ::close(fd);
        fd = next;
        if (fd < 0)
            return Status(ErrorCode::EInvalidConfig);
        struct stat st {};
        if (::fstat(fd, &st) != 0 ||
            (st.st_uid != 0 && st.st_uid != ::geteuid() && ::geteuid() != 0) ||
            ((st.st_mode & 0022) && !(st.st_uid == 0 && (st.st_mode & S_ISVTX)))) {
            ::close(fd);
            return Status(ErrorCode::EInvalidConfig);
        }
    }
    struct stat dir {};
    if (::fstat(fd, &dir) != 0 || (dir.st_mode & 077) ||
        (dir.st_uid != ::geteuid() && ::geteuid() != 0)) {
        ::close(fd);
        return Status(ErrorCode::EInvalidConfig);
    }
    directory_ = fd;
    owner_ = dir.st_uid;
    name_ = file.filename().string();
    return Status::Ok();
}
Status EstopLatch::LockClearOperation() {
    if (::geteuid() != 0)
        return Status(ErrorCode::EUnauthorized);
    const auto dir = Directory();
    if (!dir.ok())
        return dir;
    if (operation_lock_ >= 0)
        return Status(ErrorCode::EDeviceBusy);
    operation_lock_ = ::openat(directory_, (name_ + ".clear.lock").c_str(),
                               O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (!PrivateFile(operation_lock_, 0) || ::flock(operation_lock_, LOCK_EX | LOCK_NB) != 0)
        return Status(ErrorCode::EDeviceBusy);
    return Status::Ok();
}
Status EstopLatch::Open(void (*stop_before_latch_persist)(void*), void* context) {
    if (lock_ >= 0 || owns_lock_)
        return Status(ErrorCode::EDeviceBusy);
    const auto status = Directory();
    if (!status.ok())
        return status;
    const auto fd = directory_;
    bool created = false;
    lock_ = ::openat(fd, (name_ + ".lock").c_str(),
                     O_RDWR | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (lock_ >= 0)
        created = true;
    else if (errno == EEXIST)
        lock_ = ::openat(fd, (name_ + ".lock").c_str(), O_RDWR | O_CLOEXEC | O_NOFOLLOW);
    if (lock_ < 0)
        return Status(ErrorCode::EInvalidConfig);
    const auto expected_owner = created && ::geteuid() == 0 ? 0 : owner_;
    if (!PrivateFile(lock_, expected_owner) || ::flock(lock_, LOCK_EX | LOCK_NB) != 0)
        return Status(ErrorCode::EDeviceBusy);
    owns_lock_ = true;
    if (created && ::geteuid() == 0 && ::fchown(lock_, owner_, -1) != 0)
        return Status(ErrorCode::EInternal);
    struct stat temporary {};
    if (::fstatat(fd, (name_ + ".new").c_str(), &temporary, AT_SYMLINK_NOFOLLOW) == 0) {
        if (!S_ISREG(temporary.st_mode) || temporary.st_uid != owner_ || temporary.st_nlink != 1 ||
            (temporary.st_mode & 077) || ::unlinkat(fd, (name_ + ".new").c_str(), 0) != 0 ||
            ::fsync(fd) != 0)
            return Status(ErrorCode::EInvalidConfig);
    } else if (errno != ENOENT)
        return Status(ErrorCode::EInvalidConfig);
    struct stat existing {};
    if (::fstatat(fd, name_.c_str(), &existing, AT_SYMLINK_NOFOLLOW) == 0 &&
        (!S_ISREG(existing.st_mode) || existing.st_uid != owner_ || existing.st_nlink != 1 ||
         (existing.st_mode & 077)))
        return Status(ErrorCode::EInvalidConfig);
    const int state = ::openat(fd, name_.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    std::string text;
    char buffer[1024];
    bool valid = PrivateFile(state, owner_);
    if (valid)
        for (;;) {
            const auto n = ::read(state, buffer, sizeof(buffer));
            if (n < 0 && errno == EINTR)
                continue;
            if (n < 0 || text.size() + (n > 0 ? static_cast<size_t>(n) : 0) > 65536) {
                valid = false;
                break;
            }
            if (!n)
                break;
            text.append(buffer, static_cast<size_t>(n));
        }
    if (state >= 0)
        ::close(state);
    std::string reason = "missing_or_invalid_state";
    if (valid && protocol::IsStrictJson(text))
        try {
            const auto j = nlohmann::json::parse(text);
            bool valid_reasons = j.at("reasons").is_array();
            if (valid_reasons)
                for (const auto& item : j.at("reasons"))
                    if (!item.is_string() || item.get<std::string>().size() > 128)
                        valid_reasons = false;
            if (j.is_object() &&
                (j.size() == 4 && j.contains("updated_us") &&
                 j["updated_us"].is_number_unsigned() && j["updated_us"].get<uint64_t>() > 0) &&
                j.at("version") == 1 && valid_reasons && j.at("reasons").is_array() &&
                j["reasons"].size() <= 32 &&
                (j.at("state") == "cleared" || j.at("state") == "running" ||
                 j.at("state") == "latched")) {
                reasons_ = j["reasons"].dump();
                reason = j["state"] == "running" ? "unclean_restart" : "persistent_latch";
            }
        } catch (...) {
        }
    // 锁存只在本次运行期内有效：开机一律先回到运行态，历史原因留在 reasons 里供排查。
    // 现场要求"只有长按 L2 才进急停、重启即解除"，正常停机、进程重启、离线模块给不出
    // 停车证据都不允许把整机钉在急停上。只有连运行态都写不下去（文件不可信）时才退回锁存。
    if (Write("running").ok()) {
        latched_ = false;
        healthy_ = true;
        return Status::Ok();
    }
    healthy_ = false;
    if (stop_before_latch_persist)
        stop_before_latch_persist(context);
    return Latch(reason.c_str());
}
Status EstopLatch::Write(const std::string& state) {
    if (!owns_lock_ || directory_ < 0 || lock_ < 0)
        return Status(ErrorCode::EDeviceBusy);
    const auto bytes = nlohmann::json{{"version", 1},
                                      {"state", state},
                                      {"updated_us", WallClockUs()},
                                      {"reasons", nlohmann::json::parse(reasons_)}}
                           .dump();
    const std::string temporary = name_ + ".new";
    const int fd = ::openat(directory_, temporary.c_str(),
                            O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (fd < 0)
        return Status(ErrorCode::EInternal);
    bool ok = (::geteuid() != 0 || ::fchown(fd, owner_, -1) == 0) && WriteAll(fd, bytes) &&
              ::fsync(fd) == 0;
    if (::close(fd) != 0)
        ok = false;
    if (ok)
        ok = ::renameat(directory_, temporary.c_str(), directory_, name_.c_str()) == 0 &&
             ::fsync(directory_) == 0;
    ::unlinkat(directory_, temporary.c_str(), 0);
    return ok ? Status::Ok() : Status(ErrorCode::EInternal);
}
Status EstopLatch::Latch(const char* reason) {
    latched_ = true;
    if (!owns_lock_) {
        healthy_ = false;
        return Status(ErrorCode::EDeviceBusy);
    }
    auto reasons = nlohmann::json::parse(reasons_);
    bool found = false;
    for (const auto& item : reasons)
        if (item == reason)
            found = true;
    if (found && healthy_ && !signed_clear_pending_)
        return Status::Ok();  // Existing durable reason needs no repeated fsync.
    if (!found && reasons.size() < 32)
        reasons.push_back(reason);
    reasons_ = reasons.dump();
    healthy_ = directory_ >= 0 && Write("latched").ok();
    if (healthy_) signed_clear_pending_ = false;
    return healthy_ ? Status::Ok() : Status(ErrorCode::EInternal);
}
Status EstopLatch::PersistSignedClear(const std::string& key_id, const std::string& command_id) {
    if (!latched_ || !healthy_ || !owns_lock_ || directory_ < 0 ||
        key_id.size() != 64 || command_id.empty() || command_id.size() > 128)
        return Status(ErrorCode::ECommandRejected);
    const auto audit_name = name_ + ".signed-audit.jsonl";
    const int fd = ::openat(directory_, audit_name.c_str(),
                            O_WRONLY | O_APPEND | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600);
    const auto audit = nlohmann::json{{"timestamp_us", WallClockUs()},
                                      {"key_id", key_id}, {"command_id", command_id},
                                      {"action", "durable_clear_intent"},
                                      {"original_reasons", nlohmann::json::parse(reasons_)}}
                           .dump() + "\n";
    struct stat st {};
    // Separate from root's 0600 audit; reject links/unsafe ownership and never truncate.
    // The exact record must fit within the fixed 64 KiB budget, including the last byte.
    bool ok = PrivateFile(fd, owner_) && ::fstat(fd, &st) == 0 &&
              (st.st_mode & 0777) == 0600 && st.st_size >= 0 &&
              static_cast<std::uint64_t>(st.st_size) + audit.size() <= 65536 &&
              WriteAll(fd, audit) && ::fsync(fd) == 0;
    if (fd >= 0 && ::close(fd) != 0) ok = false;
    if (!ok || ::fsync(directory_) != 0) {
        healthy_ = false;
        return Status(ErrorCode::EInternal);
    }
    // Keep original reasons in memory until RT commit. A stale/expired commit
    // writes a new latch; a process crash with this marker yields unclean_restart.
    signed_clear_pending_ = true;
    const auto status = Write("running");
    if (!status.ok()) healthy_ = false;
    return status;
}
void EstopLatch::ConfirmSignedClear() {
    latched_ = false;
    signed_clear_pending_ = false;
    reasons_ = "[]";
}
Status EstopLatch::ClearForRoot() {
    if (::geteuid() != 0 || directory_ < 0 || lock_ < 0 || !owns_lock_)
        return Status(ErrorCode::EUnauthorized);
    const auto audit_name = name_ + ".audit.jsonl";
    const int fd = ::openat(directory_, audit_name.c_str(),
                            O_WRONLY | O_APPEND | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600);
    const auto audit = nlohmann::json{{"timestamp_us", WallClockUs()},
                                      {"uid", ::getuid()},
                                      {"action", "clear_estop_latch"},
                                      {"original_reasons", nlohmann::json::parse(reasons_)}}
                           .dump() +
                       "\n";
    bool ok = PrivateFile(fd, 0) && WriteAll(fd, audit) && ::fsync(fd) == 0;
    if (fd >= 0)
        ::close(fd);
    if (!ok || ::fsync(directory_) != 0)
        return Status(ErrorCode::EInternal);
    const auto old_reasons = reasons_;
    reasons_ = "[]";  // A new cycle starts clean; full prior reasons are retained in audit.
    const auto status = Write("cleared");
    if (!status.ok())
        reasons_ = old_reasons;
    if (status.ok())
        latched_ = false;
    return status;
}
}  // namespace km3::middleware
