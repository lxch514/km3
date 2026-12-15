#include "km3/core/safety_journal.hpp"
#include "km3/core/log_retention.hpp"
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sys/stat.h>
#include <unistd.h>
#include <fcntl.h>
namespace {
int checks = 0, failures = 0;
void Check(bool ok, const char* label) {
    ++checks;
    if (!ok) {
        ++failures;
        std::cerr << "FAIL " << label << '\n';
    }
}
km3::ipc::StopOutcome Event(uint64_t seq) {
    km3::ipc::StopOutcome e;
    e.set_instance_id(1);
    e.set_runtime_id("climb.main");
    e.set_event_seq(seq);
    e.set_execution_state("unknown");
    e.set_completion_basis("unconfirmed");
    e.set_error_code("ECOMMAND_TIMEOUT");
    return e;
}
}  // namespace
int main() {
    using namespace km3::core;
    char temp[] = "/tmp/km3-safety-journal-XXXXXX";
    const auto* directory = ::mkdtemp(temp);
    Check(directory != nullptr, "private journal fixture");
    if (!directory)
        return 1;
    const auto path = (std::filesystem::path(directory) / "safety.jsonl").string();
    const std::string boot = "550e8400-e29b-41d4-a716-446655440000",
                      nextboot = "550e8400-e29b-41d4-a716-446655440001";
    {
        SafetyJournal journal(path);
        Check(journal.Open().ok(), "new journal opens");
        google::protobuf::RepeatedPtrField<km3::ipc::StopOutcome> events;
        *events.Add() = Event(1);
        auto first = journal.Consume(boot, events, 1);
        Check(first.ok() && first.value() == 1, "durable event consumed before ACK");
        const auto size = std::filesystem::file_size(path);
        Check(journal.Consume(boot, events, 1).ok() && std::filesystem::file_size(path) == size,
              "duplicate event not appended twice");
    }
    {
        SafetyJournal journal(path);
        Check(journal.Open().ok() && journal.Acknowledged(boot) == 1,
              "ACK highwater recovers from receipt file");
        google::protobuf::RepeatedPtrField<km3::ipc::StopOutcome> events;
        *events.Add() = Event(2);
        Check(journal.Consume(boot, events, 2).ok(), "next contiguous event persists");
        Check(journal.Consume(boot, events, 1).ok() && journal.Acknowledged(boot) == 2,
              "reordered state cannot lower ACK");
        events.Clear();
        *events.Add() = Event(1);
        Check(journal.Consume(nextboot, events, 1).ok() && journal.Acknowledged(nextboot) == 1,
              "new boot has independent sequence domain");
        const auto size = std::filesystem::file_size(path);
        events.Clear();
        *events.Add() = Event(4);
        Check(!journal.Consume(boot, events, 4).ok() && !journal.Healthy(),
              "gap cannot be silently acknowledged");
        Check(std::filesystem::file_size(path) == size, "rejected event preserves durable prefix");
    }
    {
        SafetyJournal journal(path);
        Check(journal.Open().ok() && journal.Acknowledged(boot) == 2,
              "restart after rejected gap retains known receipts");
    }
    {
        std::ofstream stream(path, std::ios::app);
        stream << "{partial";
    }
    {
        SafetyJournal journal(path);
        Check(journal.Open().ok() && journal.Acknowledged(boot)==2,
              "partial ACTIVE crash tail truncates only uncommitted bytes and recovers ACK");
    }
    const auto link = (std::filesystem::path(directory) / "symlink").string();
    ::symlink(path.c_str(), link.c_str());
    {
        SafetyJournal journal(link);
        Check(!journal.Open().ok(), "journal symlink rejected");
    }
    const auto rotated_path=std::string(directory)+"/rotating.jsonl";
    {
        SafetyJournal rotating(rotated_path,512,1,16384);
        Check(rotating.Open().ok(),"small rotating safety journal opens");
        for(uint64_t n=1;n<=30;++n) {
            google::protobuf::RepeatedPtrField<km3::ipc::StopOutcome> events;
            *events.Add()=Event(n);
            Check(rotating.Consume(boot,events,n).ok(),"rotated receipts append contiguously");
            Check(std::filesystem::file_size(rotated_path)<=512,"active safety file capped");
        }
        const auto archives=LogArchives(rotated_path,16384);
        Check(archives.ok() && !archives.value().empty(),"safety archive generations retained");
    }
    {
        SafetyJournal recovered(rotated_path,512,1,16384);
        Check(recovered.Open().ok() && recovered.Acknowledged(boot)==30,
              "restart reconstructs ACK across ALL safety archives");
        google::protobuf::RepeatedPtrField<km3::ipc::StopOutcome> events;
        *events.Add()=Event(31);
        Check(recovered.Consume(boot,events,31).ok(),"next event after rotated restart accepted");
    }
    {
        const auto archives=LogArchives(rotated_path,16384);
        Check(archives.ok(),"archive inventory before rename crash");
        const auto last=archives.value().back();
        const auto generation=std::stoull(last.substr(last.rfind('.')+1))+1;
        char suffix[40];std::snprintf(suffix,sizeof(suffix),".archive.%020llu",static_cast<unsigned long long>(generation));
        std::filesystem::rename(rotated_path,rotated_path+suffix);
        SafetyJournal crash(rotated_path,512,1,16384);
        Check(crash.Open().ok() && crash.Acknowledged(boot)==31,
              "rename-before-new-active crash recovers contiguous receipts");
    }
    {
        const auto archives=LogArchives(rotated_path,16384);Check(archives.ok() && !archives.value().empty(),"archive corruption fixture");
        const auto archive=archives.value().back();
        {std::ofstream damaged(archive,std::ios::app);damaged<<"{partial";}
        const auto original=std::filesystem::file_size(archive);
        SafetyJournal strict(rotated_path,512,1,16384);
        Check(!strict.Open().ok(),"incomplete archived tail remains corruption and fails closed");
        Check(std::filesystem::file_size(archive)==original,"archive corruption is never truncated");
    }
    const auto quota_path=std::string(directory)+"/quota.jsonl";
    {
        SafetyJournal quota(quota_path,256,1,512);
        Check(quota.Open().ok(),"finite archive quota opens");
        bool stopped=false;
        for(uint64_t n=1;n<20;++n) {
            google::protobuf::RepeatedPtrField<km3::ipc::StopOutcome> events;*events.Add()=Event(n);
            if(!quota.Consume(boot,events,n)) { stopped=true;break; }
        }
        Check(stopped && !quota.Healthy(),"archive quota poisons ordinary log health without deletion");
        const auto archives=LogArchives(quota_path,512);
        Check(archives.ok() && !archives.value().empty(),"quota exhaustion preserves existing safety archives");
        uint64_t total=std::filesystem::file_size(quota_path);
        for(const auto& archive:archives.value())total+=std::filesystem::file_size(archive);
        Check(total<=768,"retained safety disk bounded by quota plus active cap");
    }
    const auto ordinary=std::string(directory)+"/ordinary.log";
    {
        std::ofstream out(ordinary);out<<std::string(512,'a');
    }
    ::chmod(ordinary.c_str(),0600);
    struct stat before{};::stat(ordinary.c_str(),&before);
    Check(RotateLog(ordinary,256,1,1024,false,false).ok(),"ordinary owner log rename rotation");
    struct stat after{};::stat(ordinary.c_str(),&after);
    Check(before.st_ino!=after.st_ino && after.st_size==0,"new active inode has bounded size");
    {
        std::ofstream out(ordinary,std::ios::app);out<<"next";
    }
    timespec expired[2]{{1,0},{1,0}};::utimensat(AT_FDCWD,ordinary.c_str(),expired,0);
    Check(RotateLog(ordinary,256,1,1024,false,false).ok() && std::filesystem::file_size(ordinary)==0,
          "log_retention_days rotates aged active files");
    const auto ordinary_archives=LogArchives(ordinary,1024);
    for(const auto& archive:ordinary_archives.value())::utimensat(AT_FDCWD,archive.c_str(),expired,0);
    Check(RotateLog(ordinary,256,1,1024,false).ok() && LogArchives(ordinary,1024).value().empty(),
          "ordinary aged archives are removed");
    ::unlink(link.c_str());
    ::unlink(path.c_str());
    std::filesystem::remove_all(directory);
    std::cout << checks << " checks, " << failures << " failures\n";
    return failures ? 1 : 0;
}
