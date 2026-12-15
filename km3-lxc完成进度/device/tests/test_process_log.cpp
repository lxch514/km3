#include "km3/config.hpp"
#include "km3/core/log_retention.hpp"
#include "test_harness.hpp"
#include <atomic>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <set>
#include <sys/stat.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>
KM3_TEST(concurrent_stdio_writers_reopen_both_descriptors_without_lost_lines) {
    char directory[] = "/tmp/km3-process-log-XXXXXX";
    KM3_REQUIRE(::mkdtemp(directory) != nullptr);
    const auto logs = std::string(directory) + "/logs";
    std::filesystem::create_directory(logs);
    ::chmod(logs.c_str(), 0700);
    const auto path = logs + "/km3-core.log";
    std::fflush(nullptr);  // Do not flush inherited parent test-runner text into the child log.
    const auto child = ::fork();
    KM3_REQUIRE(child >= 0);
    if (!child) {
        const int fd = ::open(path.c_str(), O_WRONLY | O_CREAT | O_APPEND, 0600);
        if (fd < 0 || ::dup2(fd, 1) < 0 || ::dup2(fd, 2) < 0)
            ::_exit(2);
        ::close(fd);
        std::setvbuf(stdout, nullptr, _IOLBF, 0);
        km3::StorageConfig config;
        config.data_root = directory;
        config.log_max_bytes = 1024;
        config.log_archive_max_bytes = 1048576;
        std::atomic<unsigned> done{0};
        std::thread out([&] {
            for (unsigned n = 0; n < 2000; ++n) std::printf("out-%u\n", n);
            ++done;
        });
        std::thread err([&] {
            for (unsigned n = 0; n < 2000; ++n) std::fprintf(stderr, "err-%u\n", n);
            ++done;
        });
        while (done.load() < 2)
            if (!km3::core::RotateProcessLog(config).ok())
                ::_exit(3);
        out.join();
        err.join();
        if (!km3::core::RotateProcessLog(config, true).ok())
            ::_exit(4);
        struct stat a {
        }, b{}, active{};
        if (::fstat(1, &a) != 0 || ::fstat(2, &b) != 0 || ::stat(path.c_str(), &active) != 0 ||
            a.st_ino != b.st_ino || a.st_ino != active.st_ino)
            ::_exit(5);
        std::fflush(stdout);
        std::fflush(stderr);
        ::_exit(0);
    }
    int status = 0;
    ::waitpid(child, &status, 0);
    KM3_REQUIRE(WIFEXITED(status) && WEXITSTATUS(status) == 0);
    auto archives = km3::core::LogArchives(path, 1048576);
    KM3_REQUIRE(archives.ok());
    auto files = archives.value();
    files.push_back(path);
    std::set<std::string> lines;
    size_t count = 0;
    for (const auto& file : files) {
        std::ifstream in(file);
        std::string line;
        while (std::getline(in, line)) {
            ++count;
            lines.insert(line);
        }
    }
    KM3_CHECK_EQ(count, size_t{4000});
    KM3_CHECK_EQ(lines.size(), size_t{4000});
    for (unsigned n = 0; n < 2000; ++n) {
        KM3_CHECK(lines.count("out-" + std::to_string(n)) == 1);
        KM3_CHECK(lines.count("err-" + std::to_string(n)) == 1);
    }
    KM3_CHECK(std::filesystem::file_size(path) <= 1024);
    std::filesystem::remove_all(directory);
}
namespace {
const char* failure_stage = nullptr;
}
extern "C" bool km3_log_rotation_fault(const char* stage) {
    return failure_stage && std::string(stage) == failure_stage;
}
KM3_TEST(rotation_failures_preserve_active_writer_and_next_attempt_bounds_growth) {
    for (const auto* stage : {"create", "new-fsync", "after-rename", "directory-fsync"}) {
        char directory[] = "/tmp/km3-log-fault-XXXXXX";
        KM3_REQUIRE(::mkdtemp(directory) != nullptr);
        const auto logs = std::string(directory) + "/logs";
        std::filesystem::create_directory(logs);
        ::chmod(logs.c_str(), 0700);
        const auto path = logs + "/km3-core.log";
        std::fflush(nullptr);
        const auto child = ::fork();
        KM3_REQUIRE(child >= 0);
        if (!child) {
            const int fd = ::open(path.c_str(), O_WRONLY | O_CREAT | O_APPEND, 0600);
            if (fd < 0 || ::dup2(fd, 1) < 0 || ::dup2(fd, 2) < 0) ::_exit(2);
            ::close(fd);
            km3::StorageConfig config;
            config.data_root = directory;
            config.log_max_bytes = 32;
            std::printf("before-failure\n");
            failure_stage = stage;
            if (km3::core::RotateProcessLog(config, true).ok()) ::_exit(3);
            struct stat writer{}, active{};
            if (::fstat(1, &writer) || ::stat(path.c_str(), &active) ||
                writer.st_ino != active.st_ino) ::_exit(4);
            std::fprintf(stderr, "after-failure\n");
            failure_stage = nullptr;
            for (int n = 0; n < 100; ++n) {
                std::printf("continued-%d\n", n);
                if (!km3::core::RotateProcessLog(config).ok()) ::_exit(5);
            }
            if (!km3::core::RotateProcessLog(config, true).ok()) ::_exit(6);
            ::_exit(0);
        }
        int status = 0;
        ::waitpid(child, &status, 0);
        KM3_REQUIRE(WIFEXITED(status) && WEXITSTATUS(status) == 0);
        auto archives = km3::core::LogArchives(path, 1048576);
        KM3_REQUIRE(archives.ok());
        auto files = archives.value();
        files.push_back(path);
        std::set<std::string> lines;
        size_t count = 0;
        for (const auto& file : files) {
            std::ifstream input(file);
            std::string line;
            while (std::getline(input, line)) { ++count; lines.insert(line); }
        }
        KM3_CHECK_EQ(count, size_t{102});
        KM3_CHECK_EQ(lines.size(), size_t{102});
        KM3_CHECK(lines.count("before-failure") == 1);
        KM3_CHECK(lines.count("after-failure") == 1);
        KM3_CHECK(std::filesystem::file_size(path) <= 32);
        std::filesystem::remove_all(directory);
    }
}
KM3_TEST(previous_archive_descriptors_are_reattached_after_partial_switch_failure) {
    for (const bool both : {false, true}) {
        char directory[] = "/tmp/km3-log-recover-XXXXXX";
        KM3_REQUIRE(::mkdtemp(directory) != nullptr);
        const auto logs = std::string(directory) + "/logs";
        std::filesystem::create_directory(logs);
        ::chmod(logs.c_str(), 0700);
        const auto path = logs + "/km3-core.log";
        std::fflush(nullptr);
        const auto child = ::fork();
        KM3_REQUIRE(child >= 0);
        if (!child) {
            const int fd = ::open(path.c_str(), O_WRONLY | O_CREAT | O_APPEND, 0600);
            if (fd < 0 || ::dup2(fd, 1) < 0 || ::dup2(fd, 2) < 0) ::_exit(2);
            ::close(fd);
            km3::StorageConfig config;
            config.data_root = directory;
            std::printf("before\n");
            if (!km3::core::RotateProcessLog(config, true).ok()) ::_exit(3);
            auto archives = km3::core::LogArchives(path, 1048576);
            if (!archives || archives.value().size() != 1) ::_exit(4);
            const int archive = ::open(archives.value()[0].c_str(), O_WRONLY | O_APPEND);
            if (archive < 0 || ::dup2(archive, 2) < 0 ||
                (both && ::dup2(archive, 1) < 0)) ::_exit(5);
            ::close(archive);
            std::fprintf(stderr, "archive-after\n");
            if (!km3::core::RotateProcessLog(config).ok()) ::_exit(6);
            struct stat out{}, err{}, active{};
            if (::fstat(1, &out) || ::fstat(2, &err) || ::stat(path.c_str(), &active) ||
                out.st_ino != active.st_ino || err.st_ino != active.st_ino) ::_exit(7);
            std::printf("active-after\n");
            std::fflush(stdout);
            ::_exit(0);
        }
        int status = 0;
        ::waitpid(child, &status, 0);
        KM3_REQUIRE(WIFEXITED(status) && WEXITSTATUS(status) == 0);
        std::ifstream input(path);
        std::string line;
        std::getline(input, line);
        KM3_CHECK_EQ(line, std::string("active-after"));
        std::filesystem::remove_all(directory);
    }
}
KM3_TEST_MAIN()
