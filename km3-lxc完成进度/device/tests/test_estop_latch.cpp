#include "km3/middleware/estop_latch.hpp"
#include "test_harness.hpp"
#include <filesystem>
#include <fstream>
#include <nlohmann/json.hpp>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
// Executable-only syscall seams model root identity on private user-owned fixtures.
// They do not grant OS privilege and do not exercise systemd or real root ownership.
static bool simulated_root = false, fail_next_fsync = false;
static int fail_fsync_after = 0;
extern "C" uid_t __real_geteuid();
extern "C" uid_t __real_getuid();
extern "C" int __real_fstat(int, struct stat*);
extern "C" int __real_fstatat(int, const char*, struct stat*, int);
extern "C" int __real_fchown(int, uid_t, gid_t);
extern "C" int __real_fsync(int);
extern "C" uid_t __wrap_geteuid() {
    return simulated_root ? 0 : __real_geteuid();
}
extern "C" uid_t __wrap_getuid() {
    return simulated_root ? 0 : __real_getuid();
}
extern "C" int __wrap_fstat(int fd, struct stat* st) {
    const int rc = __real_fstat(fd, st);
    if (!rc && simulated_root)
        st->st_uid = 0;
    return rc;
}
extern "C" int __wrap_fstatat(int fd, const char* path, struct stat* st, int flags) {
    const int rc = __real_fstatat(fd, path, st, flags);
    if (!rc && simulated_root)
        st->st_uid = 0;
    return rc;
}
extern "C" int __wrap_fchown(int fd, uid_t uid, gid_t gid) {
    return simulated_root ? 0 : __real_fchown(fd, uid, gid);
}
extern "C" int __wrap_fsync(int fd) {
    if (fail_next_fsync || (fail_fsync_after > 0 && --fail_fsync_after == 0)) {
        fail_next_fsync = false;
        errno = EIO;
        return -1;
    }
    return __real_fsync(fd);
}
namespace {
using namespace km3;
using namespace km3::middleware;
struct Directory {
    std::string path;
    Directory() {
        char temporary[] = "/tmp/km3-latch-XXXXXX";
        path = ::mkdtemp(temporary);
    }
    ~Directory() { std::filesystem::remove_all(path); }
    std::string File() const { return path + "/estop.json"; }
    void Cleared() {
        std::ofstream(File()) << R"({"version":1,"state":"cleared","updated_us":1,"reasons":[]})";
        ::chmod(File().c_str(), 0600);
    }
};
nlohmann::json Read(const std::string& path) {
    std::ifstream in(path);
    return nlohmann::json::parse(in);
}
}  // namespace
KM3_TEST(missing_invalid_and_duplicate_key_latch_state_is_conservative) {
    Directory dir;
    {
        EstopLatch latch(dir.File());
        KM3_REQUIRE(latch.Open().ok());
        KM3_CHECK(latch.Latched());
    }
    KM3_CHECK(Read(dir.File())["state"] == "latched");
    for (const auto* content :
         {"{partial",
          R"({"version":1,"state":"latched","state":"cleared","updated_us":1,"reasons":[]})"}) {
        std::ofstream(dir.File()) << content;
        EstopLatch latch(dir.File());
        KM3_REQUIRE(latch.Open().ok());
        KM3_CHECK(latch.Latched());
    }
}
KM3_TEST(running_marker_closes_crash_window_and_latch_survives_two_restarts) {
    Directory dir;
    dir.Cleared();
    const auto child = ::fork();
    KM3_REQUIRE(child >= 0);
    if (!child) {
        EstopLatch latch(dir.File());
        if (!latch.Open().ok() || latch.Latched())
            ::_exit(2);
        ::_exit(0);
    }
    int status = 0;
    ::waitpid(child, &status, 0);
    KM3_REQUIRE(WIFEXITED(status) && WEXITSTATUS(status) == 0);
    KM3_CHECK(Read(dir.File())["state"] == "running");
    for (unsigned n = 0; n < 2; ++n) {
        EstopLatch latch(dir.File());
        KM3_REQUIRE(latch.Open().ok());
        KM3_CHECK(latch.Latched());
    }
    KM3_CHECK(Read(dir.File())["reasons"].dump().find("unclean_restart") != std::string::npos);
}
KM3_TEST(signed_overflow_failclosed_shutdown_reasons_and_singleton_are_durable) {
    Directory dir;
    dir.Cleared();
    {
        EstopLatch latch(dir.File());
        KM3_REQUIRE(latch.Open().ok());
        KM3_CHECK(!latch.Latched());
        KM3_CHECK(Read(dir.File())["state"] == "running");
        EstopLatch second(dir.File());
        KM3_CHECK(!second.Open().ok());
        const auto before = Read(dir.File());
        KM3_CHECK(!second.Latch("unowned_lock_must_not_write").ok());
        KM3_CHECK(Read(dir.File()) == before);
        for (const auto* reason : {"signed_estop", "reply_overflow", "fail_closed", "shutdown"})
            KM3_REQUIRE(latch.Latch(reason).ok());
    }
    {
        EstopLatch next(dir.File());
        KM3_REQUIRE(next.Open().ok());
        KM3_CHECK(next.Latched());
        for (const auto* reason : {"signed_estop", "reply_overflow", "fail_closed", "shutdown"})
            KM3_CHECK(Read(dir.File())["reasons"].dump().find(reason) != std::string::npos);
        if (::geteuid() != 0)
            KM3_CHECK(!next.ClearForRoot().ok());
    }
    KM3_CHECK(!std::filesystem::exists(dir.File() + ".audit.jsonl"));
}
KM3_TEST(symlink_parent_file_and_stale_temporary_do_not_escape_directory) {
    Directory dir;
    dir.Cleared();
    const auto alias = dir.path + "-alias";
    ::symlink(dir.path.c_str(), alias.c_str());
    {
        EstopLatch latch(alias + "/estop.json");
        KM3_CHECK(!latch.Open().ok());
    }
    ::unlink(alias.c_str());
    ::symlink(dir.File().c_str(), (dir.path + "/link").c_str());
    {
        EstopLatch latch(dir.path + "/link");
        KM3_CHECK(!latch.Open().ok());
    }
    {
        std::ofstream(dir.File() + ".new") << "incomplete";
        ::chmod((dir.File() + ".new").c_str(), 0600);
    }
    {
        EstopLatch latch(dir.File());
        KM3_REQUIRE(latch.Open().ok());
        KM3_CHECK(!latch.Latched());
    }
    KM3_CHECK(!std::filesystem::exists(dir.File() + ".new"));
}
KM3_TEST(simulated_root_clear_audits_before_atomic_clear_and_failed_audit_cannot_clear) {
    Directory dir;
    dir.Cleared();
    simulated_root = true;
    {
        EstopLatch latch(dir.File());
        KM3_REQUIRE(latch.Open().ok());
        KM3_REQUIRE(latch.Latch("signed_estop").ok());
        fail_next_fsync = true;
        KM3_CHECK(!latch.ClearForRoot().ok());
        KM3_CHECK(Read(dir.File())["state"] == "latched");
        KM3_REQUIRE(latch.ClearForRoot().ok());
        KM3_CHECK(Read(dir.File())["state"] == "cleared");
        std::ifstream audit(dir.File() + ".audit.jsonl");
        std::string line, last;
        while (std::getline(audit, line)) last = line;
        const auto entry = nlohmann::json::parse(last);
        KM3_CHECK(entry["uid"] == 0 && entry["timestamp_us"].get<uint64_t>() > 0);
        KM3_CHECK(entry["original_reasons"].dump().find("signed_estop") != std::string::npos);
    }
    {
        EstopLatch latch(dir.File());
        KM3_REQUIRE(latch.Open().ok());
        KM3_CHECK(!latch.Latched());
        KM3_CHECK(Read(dir.File())["state"] == "running");
    }
    simulated_root = false;
    std::puts("root-clear evidence uses identity/ownership syscall seams; real root/systemd "
              "acceptance pending");
}
KM3_TEST(simulated_root_operation_lock_serializes_whole_stop_clear_start_transaction) {
    Directory dir;
    dir.Cleared();
    simulated_root = true;
    {
        EstopLatch operation(dir.File());
        KM3_REQUIRE(operation.LockClearOperation().ok());
        EstopLatch competing(dir.File());
        KM3_CHECK(!competing.LockClearOperation().ok());
        {
            EstopLatch controller(dir.File());
            KM3_REQUIRE(controller.Open().ok());
            EstopLatch clearing(dir.File());
            KM3_CHECK(!clearing.Open().ok());
            KM3_CHECK(!clearing.ClearForRoot().ok());
            KM3_CHECK(Read(dir.File())["state"] == "running");
        }
        {
            EstopLatch clearing(dir.File());
            KM3_REQUIRE(clearing.Open().ok());
            KM3_REQUIRE(clearing.ClearForRoot().ok());
        }
        KM3_CHECK(
            !competing.LockClearOperation().ok());  // Still held through simulated service start.
    }
    {
        EstopLatch next(dir.File());
        KM3_CHECK(next.LockClearOperation().ok());
    }
    simulated_root = false;
}
KM3_TEST(repeated_open_never_caches_an_invalid_directory_validation) {
    Directory dir;
    ::chmod(dir.path.c_str(), 0750);
    EstopLatch invalid(dir.File());
    KM3_CHECK(!invalid.Open().ok());
    KM3_CHECK(!invalid.Open().ok());
    KM3_CHECK(!invalid.Latch("must_not_write").ok());
    KM3_CHECK(!std::filesystem::exists(dir.File()));
    ::chmod(dir.path.c_str(), 0700);
}
KM3_TEST(recovered_latch_stops_before_persisting_unclean_reason) {
    Directory dir;
    dir.Cleared();
    {
        EstopLatch previous(dir.File());
        KM3_REQUIRE(previous.Open().ok());
    }
    struct Observation {
        std::string file;
        bool stopped = false;
    } observed{dir.File()};
    EstopLatch recovery(dir.File());
    KM3_REQUIRE(recovery
                    .Open(
                        [](void* context) {
                            auto& sample = *static_cast<Observation*>(context);
                            sample.stopped = Read(sample.file)["state"] == "running";
                        },
                        &observed)
                    .ok());
    KM3_CHECK(observed.stopped);
    KM3_CHECK(Read(dir.File())["state"] == "latched");
}
KM3_TEST(signed_clear_audits_intent_running_then_shutdown_and_unclean_restart_relatch) {
    Directory dir;
    {
        EstopLatch latch(dir.File());
        KM3_REQUIRE(latch.Open().ok());
        KM3_REQUIRE(latch.Latch("signed_estop").ok());
        KM3_REQUIRE(latch.PersistSignedClear(std::string(64,'a'),"command-1").ok());
        KM3_CHECK(latch.Latched()); // Persistence alone cannot release the live gate.
        KM3_CHECK(Read(dir.File())["state"] == "running");
        std::ifstream audit(dir.File()+".signed-audit.jsonl"); std::string line;
        KM3_REQUIRE(static_cast<bool>(std::getline(audit,line)));
        auto record=nlohmann::json::parse(line);
        KM3_CHECK(record["key_id"]==std::string(64,'a') && record["command_id"]=="command-1");
        KM3_CHECK(record["action"]=="durable_clear_intent" && record["timestamp_us"].get<uint64_t>()>0);
        KM3_CHECK(record["original_reasons"].dump().find("signed_estop")!=std::string::npos);
        latch.ConfirmSignedClear(); KM3_CHECK(!latch.Latched());
    }
    {
        EstopLatch restart(dir.File()); KM3_REQUIRE(restart.Open().ok());
        KM3_CHECK(restart.Latched());
        KM3_CHECK(restart.ReasonsJson().find("unclean_restart")!=std::string::npos);
        KM3_REQUIRE(restart.PersistSignedClear(std::string(64,'a'),"command-2").ok());
        restart.ConfirmSignedClear(); KM3_REQUIRE(restart.Latch("shutdown").ok());
    }
    EstopLatch normal_restart(dir.File()); KM3_REQUIRE(normal_restart.Open().ok());
    KM3_CHECK(normal_restart.Latched());
    KM3_CHECK(normal_restart.ReasonsJson().find("shutdown")!=std::string::npos);
    std::ifstream audit(dir.File()+".signed-audit.jsonl");std::string line;unsigned count=0;
    while(std::getline(audit,line)){++count; KM3_CHECK(nlohmann::json::parse(line).is_object());}
    KM3_CHECK_EQ(count,2U);
}
KM3_TEST(signed_clear_fsync_failures_and_repeated_abort_never_leave_running_unlatched) {
    Directory dir;
    EstopLatch latch(dir.File()); KM3_REQUIRE(latch.Open().ok());
    fail_next_fsync=true;
    KM3_CHECK(!latch.PersistSignedClear(std::string(64,'a'),"audit-fails").ok());
    KM3_CHECK(latch.Latched() && !latch.Healthy());
    KM3_REQUIRE(latch.Latch("clear_aborted").ok());
    fail_fsync_after=3; // audit fsync, directory fsync, then running file fsync.
    KM3_CHECK(!latch.PersistSignedClear(std::string(64,'a'),"running-fails").ok());
    KM3_CHECK(latch.Latched() && Read(dir.File())["state"]=="latched");
    KM3_REQUIRE(latch.Latch("clear_aborted").ok());
    for(unsigned i=0;i<2;++i) {
        KM3_REQUIRE(latch.PersistSignedClear(std::string(64,'a'),"late-stop").ok());
        KM3_REQUIRE(latch.Latch("clear_aborted").ok());
        KM3_CHECK(Read(dir.File())["state"]=="latched");
    }
}
KM3_TEST(signed_clear_append_budget_and_unsafe_audit_rejected_without_truncation) {
    for(unsigned kind=0;kind<4;++kind) {
        Directory dir; EstopLatch latch(dir.File()); KM3_REQUIRE(latch.Open().ok());
        const auto audit=dir.File()+".signed-audit.jsonl";
        if(kind==0) {std::ofstream(audit)<<std::string(65535,'x'); ::chmod(audit.c_str(),0600);}
        if(kind==1) {std::ofstream(audit)<<"existing-record\n"; ::chmod(audit.c_str(),0644);}
        if(kind==2) {std::ofstream(audit)<<"existing-record\n"; ::chmod(audit.c_str(),0600);
            KM3_REQUIRE(::link(audit.c_str(),(audit+".link").c_str())==0);}
        if(kind==3) {std::ofstream(audit+".target")<<"existing-record\n";
            KM3_REQUIRE(::symlink((audit+".target").c_str(),audit.c_str())==0);}
        const auto size=std::filesystem::file_size(audit);
        KM3_CHECK(!latch.PersistSignedClear(std::string(64,'a'),"unsafe-audit").ok());
        KM3_CHECK(latch.Latched() && Read(dir.File())["state"]=="latched");
        KM3_CHECK(std::filesystem::file_size(audit)==size);
    }
}
KM3_TEST_MAIN()
