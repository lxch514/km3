#include "ipc_trust.hpp"
#include <cerrno>
#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <sstream>
#include <sys/wait.h>
#include <cstring>
#include <elf.h>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <link.h>
#include <set>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>
namespace km3::lift::detail {
namespace fs = std::filesystem;
bool ValidateTrustedPath(const std::string& path, bool directory, unsigned uid) {
    const fs::path p(path);
    if (!p.is_absolute() || p.lexically_normal() != p)
        return false;
    fs::path current = "/";
    struct stat s {};
    if (::lstat("/", &s) || s.st_uid != uid || (s.st_mode & 0022))
        return false;
    for (const auto& part : p.relative_path()) {
        current /= part;
        if (::lstat(current.c_str(), &s) || s.st_uid != uid || (s.st_mode & 0022) ||
            S_ISLNK(s.st_mode))
            return false;
        if (current != p && !S_ISDIR(s.st_mode))
            return false;
    }
    return directory ? S_ISDIR(s.st_mode) : S_ISREG(s.st_mode);
}
namespace {
// Resolve symlinks one at a time, checking every traversed ancestor. Merely
// canonicalizing /tmp/link -> a good system file would leave a writable alias.
std::string TrustedSystemPath(const std::string& name, bool directory = false) {
    fs::path pending(name);
    if (!pending.is_absolute() || pending.lexically_normal() != pending ||
        !(name == "/lib" || name == "/usr/lib" || name.rfind("/lib/", 0) == 0 ||
          name.rfind("/usr/lib/", 0) == 0 || name == "/lib64/ld-linux-x86-64.so.2"))
        return {};
    for (unsigned links = 0; links <= 40; ++links) {
        fs::path current = "/";
        struct stat st {};
        if (::lstat("/", &st) || st.st_uid || (st.st_mode & 0022)) return {};
        bool restart = false;
        // Keep the relative path alive while iterating its components.
        const auto relative = pending.relative_path();
        for (auto it = relative.begin(); it != relative.end(); ++it) {
            // Resolve dots only after checking the preceding component. Lexical
            // normalization before traversal could hide a writable symlink hop.
            if (*it == ".") continue;
            if (*it == "..") { current = current.parent_path(); continue; }
            current /= *it;
            if (::lstat(current.c_str(), &st) || st.st_uid) return {};
            if (S_ISLNK(st.st_mode)) {
                std::error_code ec;
                auto target = fs::read_symlink(current, ec);
                if (ec) return {};
                pending = target.is_absolute() ? target : current.parent_path() / target;
                for (++it; it != relative.end(); ++it) pending /= *it;
                restart = true; break;
            }
            if ((st.st_mode & 0022) || (std::next(it) != relative.end() && !S_ISDIR(st.st_mode)))
                return {};
        }
        if (restart) continue;
        const auto value = current.string();
        if (!(value == "/usr/lib" || value == "/lib" || value.rfind("/usr/lib/", 0) == 0 ||
              value.rfind("/lib/", 0) == 0) ||
            !ValidateTrustedPath(value, directory)) return {};
        return value;
    }
    return {};
}
bool SystemPath(const std::string& name) { return !TrustedSystemPath(name).empty(); }
#if defined(__aarch64__)
constexpr std::uint16_t kMachine = EM_AARCH64;
constexpr std::uint32_t kCacheFlags = 0xa03;
constexpr const char* kInterpreter = "/lib/ld-linux-aarch64.so.1";
constexpr const char* kArch = "aarch64-linux-gnu";
constexpr const char* kLoaderName = "ld-linux-aarch64.so.1";
#elif defined(__x86_64__)
constexpr std::uint16_t kMachine = EM_X86_64;
constexpr std::uint32_t kCacheFlags = 0x303;
constexpr const char* kInterpreter = "/lib64/ld-linux-x86-64.so.2";
constexpr const char* kArch = "x86_64-linux-gnu";
constexpr const char* kLoaderName = "ld-linux-x86-64.so.2";
#else
#error Unsupported lift helper loader ABI
#endif
constexpr std::size_t kMaxInput = 16 * 1024 * 1024;
bool ReadBounded(const std::string& path, std::string& bytes, std::size_t limit) {
    std::ifstream in(path, std::ios::binary | std::ios::ate);
    const auto size = in.tellg();
    if (!in || size < 0 || static_cast<std::uint64_t>(size) > limit) return false;
    bytes.resize(static_cast<std::size_t>(size)); in.seekg(0);
    return bytes.empty() || bool(in.read(bytes.data(), size));
}
const std::set<std::string> allowed{"liblyscan.so",
                                    "libusb-1.0.so.0",
                                    "libstdc++.so.6",
                                    "libm.so.6",
                                    "libgcc_s.so.1",
                                    "libc.so.6",
                                    "libpthread.so.0",
                                    "libdl.so.2",
                                    "librt.so.1",
                                    "libudev.so.1",
                                    "libatomic.so.1",
                                    "libasan.so.6",
                                    "libasan.so.8",
                                    "libubsan.so.1",
                                    "libtsan.so.0",
                                    "libtsan.so.2",
                                    "ld-linux-aarch64.so.1",
                                    "ld-linux-x86-64.so.2"};
struct ElfInfo {
    std::vector<std::string> needed;
    std::string interpreter;
    bool origin = false;
    std::uint16_t type = 0;
};
bool ReadElf(const std::string& path, ElfInfo& out) {
    std::string bytes;
    if (!ReadBounded(path, bytes, 64 * 1024 * 1024)) return false;
    if (bytes.size() < sizeof(Elf64_Ehdr))
        return false;
    Elf64_Ehdr eh{};
    std::memcpy(&eh, bytes.data(), sizeof eh);
    if (std::memcmp(eh.e_ident, ELFMAG, SELFMAG) || eh.e_ident[EI_CLASS] != ELFCLASS64 ||
        eh.e_ident[EI_DATA] != ELFDATA2LSB || eh.e_machine != kMachine ||
        eh.e_ident[EI_VERSION] != EV_CURRENT || eh.e_phentsize != sizeof(Elf64_Phdr) ||
        eh.e_phnum > 128 || eh.e_phoff > bytes.size() ||
        eh.e_phnum * sizeof(Elf64_Phdr) > bytes.size() - eh.e_phoff)
        return false;
    out.type = eh.e_type;
    std::vector<Elf64_Phdr> ph(eh.e_phnum);
    std::memcpy(ph.data(), bytes.data() + eh.e_phoff, ph.size() * sizeof(Elf64_Phdr));
    std::vector<Elf64_Dyn> dyn;
    auto valid_range = [&](std::uint64_t offset, std::uint64_t size) {
        return offset <= bytes.size() && size <= bytes.size() - offset;
    };
    for (const auto& h : ph) {
        if (!valid_range(h.p_offset, h.p_filesz))
            return false;
        if (h.p_type == PT_INTERP) {
            if (!h.p_filesz || bytes[h.p_offset + h.p_filesz - 1] != '\0')
                return false;
            out.interpreter = bytes.data() + h.p_offset;
        }
        if (h.p_type == PT_DYNAMIC) {
            if (h.p_filesz % sizeof(Elf64_Dyn))
                return false;
            dyn.resize(h.p_filesz / sizeof(Elf64_Dyn));
            std::memcpy(dyn.data(), bytes.data() + h.p_offset, h.p_filesz);
        }
    }
    std::uint64_t table_address = 0, table_size = 0, offset = 0;
    bool table_found = false;
    for (const auto& d : dyn) {
        // These tags introduce load sources outside the supported NEEDED graph.
        if (d.d_tag == DT_AUDIT || d.d_tag == DT_DEPAUDIT ||
            d.d_tag == DT_FILTER || d.d_tag == DT_AUXILIARY) return false;
        if (d.d_tag == DT_STRTAB)
            table_address = d.d_un.d_ptr;
        if (d.d_tag == DT_STRSZ)
            table_size = d.d_un.d_val;
    }
    for (const auto& h : ph)
        if (h.p_type == PT_LOAD && table_address >= h.p_vaddr &&
            table_address - h.p_vaddr < h.p_filesz) {
            offset = h.p_offset + table_address - h.p_vaddr;
            table_found = true;
        }
    if (!table_found || !table_size || !valid_range(offset, table_size))
        return false;
    for (const auto& d : dyn) {
        if (d.d_tag != DT_NEEDED && d.d_tag != DT_RPATH && d.d_tag != DT_RUNPATH)
            continue;
        if (d.d_un.d_val >= table_size)
            return false;
        const char* s = bytes.data() + offset + d.d_un.d_val;
        if (!std::memchr(s, 0, table_size - d.d_un.d_val))
            return false;
        const std::string value(s);
        if (d.d_tag == DT_NEEDED) {
            if (!allowed.count(value))
                return false;
            out.needed.push_back(value);
        } else if (!value.empty()) {
            if (value != "$ORIGIN") return false;
            out.origin = true;
        }
    }
    return !out.needed.empty() || fs::path(path).filename().string().find("ld-linux") == 0;
}
// Cache 1.1 layout/ABI flags are specified by glibc2.35 dl-cache.h and the
// x86_64/aarch64 dl-cache.h. We inspect a conservative UNION, not its ranking:
// hwcap/ISA/OS-version metadata can only remove candidates, never add a value.
struct Sources {
    std::vector<std::string> directories, legacy;
    std::vector<std::pair<std::string, std::string>> cache;
};
std::uint32_t U32(const std::string& bytes, std::size_t at) {
    std::uint32_t value = 0;
    for (unsigned i = 0; i < 4; ++i)
        value |= std::uint32_t(static_cast<unsigned char>(bytes[at + i])) << (8 * i);
    return value;
}
// glibc's _dl_cache_libcmp compares digit runs numerically, so literal keys
// miss aliases such as libusb-1.00.so.0 for libusb-1.0.so.0. Collect a superset:
// non-digit bytes and digit-run boundaries must match, but each run is a wildcard.
// No numeric conversion means arbitrarily long runs cannot overflow this check.
// Extra version candidates can fail closed; this never broadens NEEDED names or
// default-directory basenames, which retain their exact allowlist policy.
bool CacheNameMayMatch(const std::string& candidate, const std::string& requested) {
    auto digit = [](char c) { return c >= '0' && c <= '9'; };
    std::size_t left = 0, right = 0;
    while (left < candidate.size() && right < requested.size()) {
        if (digit(candidate[left]) && digit(requested[right])) {
            do { ++left; } while (left < candidate.size() && digit(candidate[left]));
            do { ++right; } while (right < requested.size() && digit(requested[right]));
        } else {
            if (candidate[left] != requested[right]) return false;
            ++left;
            ++right;
        }
    }
    return left == candidate.size() && right == requested.size();
}
bool ParseCache(const std::string& bytes, Sources& sources) {
    if (bytes.size() < 48 || bytes.size() > kMaxInput ||
        bytes.compare(0, 20, "glibc-ld.so.cache1.1") || bytes[28] != 2) return false;
    // Reserved fields or unknown version/endianness are unsupported, offline.
    for (unsigned i = 29; i < 32; ++i) if (bytes[i]) return false;
    for (unsigned i = 36; i < 48; ++i) if (bytes[i]) return false;
    const std::size_t count = U32(bytes, 20), length = U32(bytes, 24);
    if (count > (bytes.size() - 48) / 24) return false;
    const auto start = 48 + count * 24;
    if (length > bytes.size() - start) return false;
    const auto end = start + length;
    auto string_at = [&](std::size_t offset, std::string& out) {
        if (offset < start || offset >= end) return false;
        const auto zero = bytes.find('\0', offset);
        if (zero == std::string::npos || zero >= end) return false;
        out = bytes.substr(offset, zero - offset); return !out.empty();
    };
    const std::size_t extension = U32(bytes, 32);
    if (extension) {
        if (extension < end || extension % 4 || extension > bytes.size() ||
            bytes.size() - extension < 8 || U32(bytes, extension) != 0xeaa42174u) return false;
        const std::size_t n = U32(bytes, extension + 4);
        if (n > (bytes.size() - extension - 8) / 16) return false;
        for (std::size_t i = 0; i < n; ++i) {
            const auto at = extension + 8 + 16 * i;
            const std::size_t tag = U32(bytes, at), offset = U32(bytes, at + 8), size = U32(bytes, at + 12);
            if (tag > 1 || U32(bytes, at + 4) || offset > bytes.size() || size > bytes.size() - offset ||
                (tag == 1 && (offset % 4 || !size || size % 4))) return false;
            if (tag == 1) for (std::size_t j = 0; j < size; j += 4) {
                std::string name;
                if (!string_at(U32(bytes, offset + j), name)) return false;
            }
        }
    } else if (end != bytes.size()) return false;
    for (std::size_t i = 0; i < count; ++i) {
        const auto at = 48 + i * 24;
        std::string name, path;
        if (!string_at(U32(bytes, at + 4), name) || !string_at(U32(bytes, at + 8), path)) return false;
        // Both supported glibc ABIs require exactly the native flag (not flag1).
        // Foreign ABI records cannot redirect the native loader.
        if (U32(bytes, at) == kCacheFlags &&
            std::any_of(allowed.begin(), allowed.end(), [&](const std::string& requested) {
                return CacheNameMayMatch(name, requested);
            }))
            sources.cache.emplace_back(std::move(name), std::move(path));
    }
    return true;
}
bool Component(const std::string& name) {
    return !name.empty() && name != "." && name != ".." &&
           name.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-.") == std::string::npos;
}
bool ParseHelp(const std::string& help, Sources& sources) {
    if (help.size() > 32768 || help.rfind("Usage: ", 0) != 0 || help.find('\0') != std::string::npos) return false;
    const std::string heading = "\nShared library search path:\n";
    const auto begin = help.find(heading);
    if (begin == std::string::npos || help.find(heading, begin + 1) != std::string::npos) return false;
    std::istringstream in(help.substr(begin + heading.size()));
    std::string line;
    if (!std::getline(in, line) || line != "  (libraries located via /etc/ld.so.cache)") return false;
    const std::set<std::string> expected{"/lib/" + std::string(kArch), "/usr/lib/" + std::string(kArch), "/lib", "/usr/lib"};
    std::set<std::string> seen;
    while (std::getline(in, line) && !line.empty()) {
        const std::string suffix = " (system search path)";
        if (line.rfind("  /", 0) != 0 || line.size() <= 2 + suffix.size() ||
            line.compare(line.size() - suffix.size(), suffix.size(), suffix)) return false;
        auto root = line.substr(2, line.size() - 2 - suffix.size());
        if (!expected.count(root) || !seen.insert(root).second) return false;
        sources.directories.push_back(std::move(root));
    }
    if (seen != expected || !std::getline(in, line)) return false;
    if (line == "Subdirectories of glibc-hwcaps directories, in priority order:") {
        unsigned modern = 0;
        while (std::getline(in, line) && !line.empty()) {
            if (line.rfind("  ", 0) != 0) return false;
            const auto split = line.find(' ', 2);
            if (!Component(line.substr(2, split == std::string::npos ? split : split - 2))) return false;
            if (split != std::string::npos && line.substr(split) != " (supported, searched)" &&
                line.substr(split) != " (supported)" && line.substr(split) != " (masked)" &&
                line.substr(split) != " (supported, masked)") return false;
            ++modern;
        }
        if (!modern || modern > 64) return false;
    } else if (line == "No subdirectories of glibc-hwcaps directories are searched.") {
        if (!std::getline(in, line) || !line.empty()) return false;
    } else return false;
    if (!std::getline(in, line) || line != "Legacy HWCAP subdirectories under library search path directories:") return false;
    std::set<std::string> legacy;
    while (std::getline(in, line)) {
        if (line.empty()) continue;
        if (line.rfind("  ", 0) != 0) return false;
        const auto split = line.find(' ', 2);
        auto name = line.substr(2, split == std::string::npos ? split : split - 2);
        if (!Component(name) || !legacy.insert(name).second || legacy.size() > 64) return false;
        if (split != std::string::npos) {
            const auto flags = line.substr(split);
            if (flags != " (AT_PLATFORM; supported, searched)" && flags != " (supported, searched)" &&
                flags != " (supported)" && flags != " (masked)" && flags != " (supported, masked)") return false;
        }
        sources.legacy.push_back(std::move(name));
    }
    return legacy.count("tls") != 0;
}
bool Absent(const fs::path& path) {
    struct stat st {};
    return ::lstat(path.c_str(), &st) != 0 && errno == ENOENT;
}
bool ValidateSearch(const std::string& release, const Sources& sources, bool origin = true) {
    auto roots = sources.directories;
    for (const auto& root : roots) if (TrustedSystemPath(root, true).empty()) return false;
    if (origin) roots.push_back(release);
    for (const auto& root : roots) {
        if (!Absent(fs::path(root) / "glibc-hwcaps")) return false;
        for (const auto& name : sources.legacy)
            if (!Absent(fs::path(root) / name)) return false;
    }
    return true;
}
bool Candidates(const std::string& name, const std::string& release, const Sources& sources,
                std::vector<std::string>& candidates) {
    if (!allowed.count(name)) return false;
    if (name == "liblyscan.so") { candidates.push_back(release + "/liblyscan.so"); return true; }
    if (!Absent(fs::path(release) / name)) return false;
    auto add = [&](const std::string& value) {
        auto path = TrustedSystemPath(value);
        if (path.empty()) return false;
        if (std::find(candidates.begin(), candidates.end(), path) == candidates.end())
            candidates.push_back(std::move(path));
        return true;
    };
    for (const auto& root : sources.directories) {
        const auto path = fs::path(root) / name;
        if (!Absent(path) && !add(path.string())) return false;
    }
    for (const auto& entry : sources.cache)
        if (CacheNameMayMatch(entry.first, name) && !add(entry.second)) return false;
    return !candidates.empty();
}
bool DependencyTree(const std::string& path, const std::string& release, const Sources& sources,
                    std::set<std::string>& visited) {
    if (!visited.insert(path).second) return true;
    ElfInfo elf;
    if (!ReadElf(path, elf) || (elf.origin && fs::path(path).parent_path() != release) ||
        (!elf.interpreter.empty() && !SystemPath(elf.interpreter))) return false;
    if (elf.origin && !ValidateSearch(release, sources)) return false;
    for (const auto& name : elf.needed) {
        // Only the flat release helper may introduce the vendor. Its ORIGIN
        // search is mandatory; a system DSO cannot redirect vendor via cache.
        if (name == "liblyscan.so" &&
            (path != release + "/km3-lift-runtime-helper" || !elf.origin)) return false;
        std::vector<std::string> candidates;
        if (!Candidates(name, release, sources, candidates)) return false;
        for (const auto& next : candidates)
            if (!ValidateTrustedPath(next, false) || !DependencyTree(next, release, sources, visited))
                return false;
    }
    return true;
}
bool LoadSources(const std::string& interpreter, std::string& cache, std::string& help) {
    const auto diagnostic = ReadTrustedLoaderHelp(interpreter);
    if (!diagnostic) return false;
    help = diagnostic.value();
    // Unsupported/missing cache is deliberately offline, including ENOENT.
    // No implicit fallback hides an unreadable or unsupported deployment input.
    return ValidateTrustedPath("/etc/ld.so.cache", false) && ReadBounded("/etc/ld.so.cache", cache, kMaxInput);
}
}  // namespace
Result<std::string> ReadTrustedLoaderHelp(const std::string& interpreter) {
    auto denied = [] { return Result<std::string>::Err(ErrorCode::EPermission); };
    if (fs::path(interpreter).filename() != kLoaderName) return denied();
    const auto loader = TrustedSystemPath(interpreter);
    ElfInfo elf;
    if (loader.empty() || !ReadElf(loader, elf) || !elf.needed.empty() ||
        !elf.interpreter.empty() || elf.origin || elf.type != ET_DYN) return denied();
    // Never pass a target filename: glibc self-help exits before mapping targets
    // or their dependencies, audit/preload hooks, constructors or IFUNCs.
    int pipefd[2];
    if (::pipe2(pipefd, O_CLOEXEC | O_NONBLOCK)) return denied();
    posix_spawn_file_actions_t actions;
    if (::posix_spawn_file_actions_init(&actions)) {
        ::close(pipefd[0]); ::close(pipefd[1]); return denied();
    }
    int rc = ::posix_spawn_file_actions_adddup2(&actions, pipefd[1], STDOUT_FILENO);
    if (!rc) rc = ::posix_spawn_file_actions_addclose(&actions, pipefd[0]);
    if (!rc) rc = ::posix_spawn_file_actions_addclose(&actions, pipefd[1]);
    if (!rc) rc = ::posix_spawn_file_actions_addopen(&actions, STDERR_FILENO, "/dev/null", O_WRONLY, 0);
    char* argv[]{const_cast<char*>(loader.c_str()), const_cast<char*>("--help"), nullptr};
    char* env[]{const_cast<char*>("LANG=C"), const_cast<char*>("LC_ALL=C"), nullptr};
    pid_t child = -1;
    if (!rc) rc = ::posix_spawn(&child, loader.c_str(), &actions, nullptr, argv, env);
    ::posix_spawn_file_actions_destroy(&actions); ::close(pipefd[1]);
    if (rc) { ::close(pipefd[0]); return denied(); }
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(1);
    std::string output;
    bool eof = false, valid = true, reaped = false;
    int status = 0;
    while (valid && !(eof && reaped) && std::chrono::steady_clock::now() < deadline) {
        char buffer[4096];
        const auto n = ::read(pipefd[0], buffer, sizeof buffer);
        if (n > 0) {
            output.append(buffer, static_cast<std::size_t>(n));
            if (output.size() > 32768) valid = false;
        } else if (n == 0) eof = true;
        else if (errno != EAGAIN && errno != EINTR) valid = false;
        if (!reaped) {
            const auto waited = ::waitpid(child, &status, WNOHANG);
            if (waited == child) reaped = true;
            else if (waited < 0 && errno != EINTR) { valid = false; reaped = true; }
        }
        if (!eof && valid) {
            pollfd p{pipefd[0], POLLIN, 0};
            if (::poll(&p, 1, 5) < 0 && errno != EINTR) valid = false;
        }
    }
    ::close(pipefd[0]);
    if (!reaped) {
        ::kill(child, SIGKILL);
        while (::waitpid(child, &status, 0) < 0 && errno == EINTR) {}
        return denied();
    }
    if (!valid || !eof || !WIFEXITED(status) || WEXITSTATUS(status)) return denied();
    Sources parsed;
    if (!ParseHelp(output, parsed)) return denied();
    return Result<std::string>::Ok(std::move(output));
}
std::string ResolveHelperDependency(const std::string& name, const std::string& release,
                                    const std::string& cache, const std::string& help) {
    Sources sources;
    if (!ParseCache(cache, sources) || !ParseHelp(help, sources) || !ValidateSearch(release, sources)) return {};
    std::vector<std::string> candidates;
    if (!Candidates(name, release, sources, candidates)) return {};
    std::set<std::string> visited;
    // Vendor selection is release-only; actual ELF/ancestor guard is in tree.
    if (name == "liblyscan.so") return candidates.front();
    for (const auto& path : candidates)
        if (!DependencyTree(path, release, sources, visited)) return {};
    return candidates.front();
}
std::string ResolveHelperDependency(const std::string& name, const std::string& release) {
    std::string cache, help;
    if (!LoadSources(kInterpreter, cache, help)) return {};
    return ResolveHelperDependency(name, release, cache, help);
}
bool TrustedEmptyPreload(std::uint64_t size, unsigned uid, unsigned mode) {
    return size == 0 && uid == 0 && S_ISREG(mode) && !(mode & 0022);
}
bool CheckElfPolicy(const std::string& path) {
    ElfInfo elf;
    return ReadElf(path, elf);
}
bool ValidateHelperElf(const std::string& path, const std::string& release) {
    if (!ValidateTrustedPath(release, true) || !ValidateTrustedPath(path, false))
        return false;
    ElfInfo elf;
    std::string cache, help;
    Sources sources;
    if (!ReadElf(path, elf) || elf.interpreter.empty() ||
        !LoadSources(elf.interpreter, cache, help) || !ParseCache(cache, sources) ||
        !ParseHelp(help, sources) || !ValidateSearch(release, sources, elf.origin)) return false;
    std::set<std::string> visited;
    return DependencyTree(path, release, sources, visited);
}
Result<std::string> ResolveProductionHelper() {
    // Environment sanitization cannot neutralize ld.so's system preload file.
    // Conservatively refuse any configured preload before the loader runs.
    struct stat preload {};
    if (!ValidateTrustedPath("/etc", true))
        return Result<std::string>::Err(ErrorCode::EPermission);
    const auto preload_status = ::lstat("/etc/ld.so.preload", &preload);
    if ((preload_status == 0 && (!TrustedEmptyPreload(static_cast<std::uint64_t>(preload.st_size), preload.st_uid, preload.st_mode) ||
                                 !ValidateTrustedPath("/etc/ld.so.preload", false))) || (preload_status != 0 && errno != ENOENT))
        return Result<std::string>::Err(ErrorCode::EPermission);
    char executable[4096]{};
    const auto n = ::readlink("/proc/self/exe", executable, sizeof(executable) - 1);
    if (n <= 0 || n == static_cast<ssize_t>(sizeof(executable) - 1))
        return Result<std::string>::Err(ErrorCode::EPermission);
    const fs::path exe(executable);
    const auto release = exe.parent_path();
    if (exe.filename() != "km3-rt-controller" || release.parent_path() != "/opt/km3/releases" ||
        release.filename().empty() || !ValidateTrustedPath(exe.string(), false))
        return Result<std::string>::Err(ErrorCode::EPermission);
    const auto helper = (release / "km3-lift-runtime-helper").string();
    struct stat s {};
    if (!ValidateHelperElf(helper, release.string()) || ::stat(helper.c_str(), &s) ||
        !(s.st_mode & 0111))
        return Result<std::string>::Err(ErrorCode::EPermission);
    return Result<std::string>::Ok(helper);
}
bool ValidateLoadedObjects(const std::string& release) {
    struct Context {
        const std::string& release;
        bool valid = true;
    } context{release};
    ::dl_iterate_phdr(
        [](dl_phdr_info* info, std::size_t, void* opaque) {
            auto& c = *static_cast<Context*>(opaque);
            const std::string path(info->dlpi_name);
            if (path.empty() || path == "linux-vdso.so.1")
                return 0;
            std::error_code ec;
            const auto canonical = fs::canonical(path, ec);
            const bool vendor = canonical == fs::path(c.release) / "liblyscan.so";
            if (ec || !(vendor ? ValidateTrustedPath(canonical.string(), false)
                               : SystemPath(canonical.string())))
                c.valid = false;
            return 0;
        },
        &context);
    return context.valid;
}
}  // namespace km3::lift::detail
