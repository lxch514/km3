#include "km3/core/log_retention.hpp"
#include "km3/clock.hpp"
#include "km3/config.hpp"
#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <fcntl.h>
#include <filesystem>
#include <sys/stat.h>
#include <unistd.h>
// Link-time test seam; production has no fault injector or runtime environment switch.
extern "C" bool km3_log_rotation_fault(const char*) __attribute__((weak));
namespace km3::core {
namespace {
bool Fault(const char* stage) {
    return km3_log_rotation_fault && km3_log_rotation_fault(stage);
}
bool Regular(const struct stat& st) {
    return S_ISREG(st.st_mode) && st.st_uid == ::geteuid() && st.st_nlink == 1 &&
           !(st.st_mode & 0022);
}

}  // namespace
Result<std::vector<std::string>> LogArchives(const std::string& path, uint64_t quota) {
    std::vector<std::string> files;
    std::error_code error;
    const auto file = std::filesystem::path(path);
    uint64_t bytes = 0;
    for (const auto& entry : std::filesystem::directory_iterator(file.parent_path(), error)) {
        if (entry.path().filename().string().rfind(file.filename().string() + ".archive.", 0) != 0)
            continue;
        struct stat st {};
        if (::lstat(entry.path().c_str(), &st) != 0 || !Regular(st) || st.st_size < 0 ||
            static_cast<uint64_t>(st.st_size) > quota - std::min(quota, bytes) ||
            files.size() >= 4096)
            return Result<std::vector<std::string>>::Err(ErrorCode::EInternal);
        bytes += static_cast<uint64_t>(st.st_size);
        files.push_back(entry.path().string());
    }
    if (error)
        return Result<std::vector<std::string>>::Err(ErrorCode::EInternal);
    std::sort(files.begin(), files.end());
    return Result<std::vector<std::string>>::Ok(std::move(files));
}
Status RotateLog(const std::string& path, uint64_t max_bytes, uint32_t days, uint64_t quota,
                 bool safety, bool force) {
    struct stat st {};
    if (::lstat(path.c_str(), &st) != 0)
        return errno == ENOENT ? Status::Ok() : Status(ErrorCode::EInternal);
    if (!Regular(st) || st.st_size < 0)
        return Status(ErrorCode::EInvalidConfig);
    const auto now = WallClockUs() / 1000000;
    const auto old = [&](const struct stat& entry) {
        return entry.st_mtime >= 0 && now > static_cast<uint64_t>(entry.st_mtime) &&
               now - static_cast<uint64_t>(entry.st_mtime) >= static_cast<uint64_t>(days) * 86400;
    };
    // Safety quota includes every archive. Ordinary archives may age out; safety never does.
    auto archives = LogArchives(path, UINT64_MAX);
    if (!archives)
        return Status(ErrorCode::EInternal);
    uint64_t bytes = 0;
    for (const auto& archive : archives.value()) {
        struct stat entry {};
        if (::lstat(archive.c_str(), &entry) != 0)
            return Status(ErrorCode::EInternal);
        if (!safety && old(entry)) {
            if (::unlink(archive.c_str()) != 0)
                return Status(ErrorCode::EInternal);
        } else
            bytes += static_cast<uint64_t>(entry.st_size);
    }
    if (bytes > quota)
        return Status(ErrorCode::EInternal);
    if (!force && static_cast<uint64_t>(st.st_size) < max_bytes && !old(st))
        return Status::Ok();
    if (!st.st_size)
        return Status::Ok();
    if (!safety)
        for (const auto& archive : archives.value()) {
            if (bytes + static_cast<uint64_t>(st.st_size) <= quota)
                break;
            struct stat entry {};
            if (::lstat(archive.c_str(), &entry) != 0)
                continue;
            if (::unlink(archive.c_str()) != 0)
                return Status(ErrorCode::EInternal);
            bytes -= static_cast<uint64_t>(entry.st_size);
        }
    if (static_cast<uint64_t>(st.st_size) > quota - bytes)
        return Status(ErrorCode::EInternal);
    uint64_t generation = 1;
    if (!archives.value().empty()) {
        const auto& last = archives.value().back();
        try {
            generation = std::stoull(last.substr(last.rfind('.') + 1)) + 1;
        } catch (...) {
            return Status(ErrorCode::EInvalidConfig);
        }
    }
    char suffix[40];
    std::snprintf(suffix, sizeof(suffix), ".archive.%020llu",
                  static_cast<unsigned long long>(generation));
    const auto destination = path + suffix;
    const int source = ::open(path.c_str(), O_RDWR | O_CLOEXEC | O_NOFOLLOW);
    const int dir = ::open(std::filesystem::path(path).parent_path().c_str(),
                           O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
    if (source < 0 || dir < 0) {
        if (source >= 0)
            ::close(source);
        if (dir >= 0)
            ::close(dir);
        return Status(ErrorCode::EInternal);
    }
    struct stat opened{}, directory{};
    bool ok = ::fstat(source, &opened) == 0 && Regular(opened) &&
              opened.st_dev == st.st_dev && opened.st_ino == st.st_ino &&
              ::fstat(dir, &directory) == 0 && directory.st_uid == ::geteuid() &&
              !(directory.st_mode & 0022) && ::fsync(source) == 0;
    // Prepare and sync the empty replacement BEFORE moving the active inode. An
    // ENOSPC/create/fsync failure therefore leaves every existing writer active.
    std::string temporary = path + ".pending.XXXXXX";
    int next = -1;
    if (ok && !Fault("create"))
        next = ::mkstemp(temporary.data());
    ok = ok && next >= 0;
    if (ok)
        ok = ::fcntl(next, F_SETFD, FD_CLOEXEC) == 0 &&
             !Fault("new-fsync") && ::fsync(next) == 0;
    struct stat exists {};
    if (::lstat(destination.c_str(), &exists) == 0 || errno != ENOENT)
        ok = false;
    bool renamed = false;
    if (ok) {
        renamed = ::rename(path.c_str(), destination.c_str()) == 0;
        ok = renamed;
    }
    if (ok)
        ok = !Fault("after-rename") && ::rename(temporary.c_str(), path.c_str()) == 0;
    if (ok)
        ok = !Fault("directory-fsync") && ::fsync(dir) == 0;
    if (!ok && renamed) {
        // The replacement contains no writes yet. Restore the original inode so
        // stdout/stderr and future attempts still refer to the active pathname.
        if (::rename(destination.c_str(), path.c_str()) == 0)
            (void)::fsync(dir);
        // If rollback itself fails, RotateProcessLog also recognizes archive fds
        // and reattaches them to the active path on the next owner-loop attempt.
    }
    if (next >= 0) {
        ::close(next);
        (void)::unlink(temporary.c_str());
    }
    ::close(source);
    ::close(dir);
    return ok ? Status::Ok() : Status(ErrorCode::EInternal);
}
Status RotateProcessLog(const StorageConfig& config, bool force) {
    char target[4096];
    const auto size = ::readlink("/proc/self/fd/1", target, sizeof(target));
    if (size <= 0 || size >= static_cast<ssize_t>(sizeof(target)))
        return Status::Ok();
    std::string path(target, static_cast<size_t>(size));
    const auto archive = path.rfind(".archive.");
    if (archive != std::string::npos && path.size() == archive + 29 &&
        path.find_first_not_of("0123456789", archive + 9) == std::string::npos)
        path.resize(archive);
    const auto file = std::filesystem::path(path);
    const auto name = file.filename().string();
    if (name != "km3-core.log" && name != "km3-rt-controller.log" && name != "km3-video.log")
        return Status::Ok();
    if (path.rfind(config.data_root + "/", 0) != 0 || file.parent_path().filename() != "logs")
        return Status(ErrorCode::EInvalidConfig);
    // These FILE locks cover printf/fprintf and synchronized C++ standard streams.
    // All application writers must participate; an external raw write(2) does not.
    ::flockfile(stdout);
    ::flockfile(stderr);
    struct stat directory{};
    bool ok = ::lstat(file.parent_path().c_str(), &directory) == 0 &&
              S_ISDIR(directory.st_mode) && directory.st_uid == ::geteuid() &&
              !(directory.st_mode & 0077);
    ok = ok && ::fflush(stdout) == 0 && ::fflush(stderr) == 0;
    struct stat old {
    }, err{}, current{};
    ok = ok && ::fstat(STDOUT_FILENO, &old) == 0 && Regular(old);
    bool stderr_shared =
        ::fstat(STDERR_FILENO, &err) == 0 && err.st_dev == old.st_dev && err.st_ino == old.st_ino;
    // A failed second dup2 can leave stderr on a previous archive even after
    // stdout switched successfully. Reattach that owned descriptor on retry.
    char err_target[4096];
    const auto err_size = ::readlink("/proc/self/fd/2", err_target, sizeof(err_target));
    bool stderr_archive = false;
    if (err_size > 0 && err_size < static_cast<ssize_t>(sizeof(err_target)) && Regular(err)) {
        const std::string err_path(err_target, static_cast<size_t>(err_size));
        const auto prefix = path + ".archive.";
        stderr_archive = err_path.rfind(prefix, 0) == 0 && err_path.size() == prefix.size() + 20 &&
                         err_path.find_first_not_of("0123456789", prefix.size()) == std::string::npos;
    }
    stderr_shared = stderr_shared || stderr_archive;
    const auto rotated = ok ? RotateLog(path, config.log_max_bytes, config.log_retention_days,
                                        config.log_archive_max_bytes, false, force)
                            : Status(ErrorCode::EInternal);
    // Reattach even when rotation reported a durability failure after switching.
    ok = ok && ::lstat(path.c_str(), &current) == 0 && Regular(current);
    if (ok && (current.st_ino != old.st_ino || stderr_archive)) {
        const int fd = ::open(path.c_str(), O_WRONLY | O_APPEND | O_CLOEXEC | O_NOFOLLOW);
        struct stat opened{};
        ok = fd >= 0 && ::fstat(fd, &opened) == 0 && Regular(opened) &&
             opened.st_dev == current.st_dev && opened.st_ino == current.st_ino &&
             ::dup2(fd, STDOUT_FILENO) >= 0;
        if (ok && stderr_shared)
            ok = ::dup2(fd, STDERR_FILENO) >= 0;
        if (fd >= 0)
            ::close(fd);
    }
    ::funlockfile(stderr);
    ::funlockfile(stdout);
    return ok && rotated.ok() ? Status::Ok() : Status(ErrorCode::EInternal);
}

}  // namespace km3::core
