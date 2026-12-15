#include "km3/core/safety_journal.hpp"
#include "km3/core/log_retention.hpp"
#include "km3/json_protocol.hpp"
#include "km3/security.hpp"
#include <cerrno>
#include <fcntl.h>
#include <filesystem>
#include <nlohmann/json.hpp>
#include <regex>
#include <fstream>
#include <sys/stat.h>
#include <unistd.h>
namespace km3::core {
namespace {
constexpr uint64_t kMaxBytes = 64U * 1024U * 1024U;
bool ValidEvent(const ipc::StopOutcome& e) {
    if (!e.event_seq() || !e.instance_id() || e.runtime_id().empty())
        return false;
    if (e.execution_state() == "confirmed")
        return (e.error_code().empty() || e.error_code() == "EOK") &&
               (e.completion_basis() == "write_ack" || e.completion_basis() == "feedback_reached");
    return (e.execution_state() == "unknown" || e.execution_state() == "failed") &&
           e.completion_basis() == "unconfirmed" && e.error_code() != "EOK" &&
           protocol::ParseErrorName(e.error_code()).ok();
}
bool Write(int fd, const std::string& bytes) {
    size_t done = 0;
    while (done < bytes.size()) {
        const auto n = ::write(fd, bytes.data() + done, bytes.size() - done);
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0)
            return false;
        done += static_cast<size_t>(n);
    }
    return true;
}
}  // namespace
SafetyJournal::SafetyJournal(std::string path, uint64_t max_bytes, uint32_t days, uint64_t quota)
    : path_(std::move(path)), max_bytes_(max_bytes), archive_quota_(quota), days_(days) {}
SafetyJournal::~SafetyJournal() {
    if (fd_ >= 0)
        ::close(fd_);
}
bool SafetyJournal::Healthy() const {
    return healthy_;
}
uint64_t SafetyJournal::Acknowledged(const std::string& boot) const {
    const auto it = acknowledged_.find(boot);
    return it == acknowledged_.end() ? 0 : it->second;
}
Status SafetyJournal::Open() {
    healthy_ = false;
    acknowledged_.clear();
    bytes_ = 0;
    if (fd_ >= 0) { ::close(fd_); fd_ = -1; }
    auto archives = LogArchives(path_, archive_quota_);
    if (!archives) return Status(ErrorCode::EInternal);
    auto files = archives.value(); files.push_back(path_);
    auto parse = [&](const std::string& line) -> bool {
        try {
            if (!protocol::IsStrictJson(line)) return false;
            const auto record = nlohmann::json::parse(line);
            if (!record.is_object() || record.size() != 2 || !record.at("boot_id").is_string() ||
                !record.at("event").is_string()) return false;
            const auto boot = record.at("boot_id").get<std::string>();
            auto bytes = security::DecodeBase64(record.at("event").get<std::string>());
            ipc::StopOutcome event;
            static const std::regex uuid("[0-9a-f]{8}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{12}");
            if (!std::regex_match(boot,uuid) || !bytes ||
                !event.ParseFromArray(bytes.value().data(),static_cast<int>(bytes.value().size())) ||
                !ValidEvent(event) || event.event_seq() != Acknowledged(boot)+1) return false;
            acknowledged_[boot] = event.event_seq();
            return true;
        } catch (...) { return false; }
    };
    // Rebuild contiguous per-boot ACK prefixes from every retained archive, in generation
    // order. Missing active file after rename is recovered from the durable archive.
    for (const auto& file : files) {
        const bool active = file == path_;
        const int input = ::open(file.c_str(),O_RDONLY|O_CLOEXEC|O_NOFOLLOW);
        if (input < 0 && active && errno == ENOENT) continue;
        struct stat st{};
        bool valid = input >= 0 && ::fstat(input,&st)==0 && S_ISREG(st.st_mode) &&
            st.st_uid == ::geteuid() && !(st.st_mode & 077) && st.st_nlink == 1 &&
            st.st_size >= 0 && static_cast<uint64_t>(st.st_size) <= kMaxBytes;
        std::string pending;
        uint64_t committed_bytes=0;
        char buffer[8192];
        while(valid) {
            const auto n = ::read(input,buffer,sizeof(buffer));
            if(n<0 && errno==EINTR)continue;
            if(n<0) {valid=false;break;}
            if(!n)break;
            pending.append(buffer,static_cast<size_t>(n));
            size_t newline;
            while((newline=pending.find('\n'))!=std::string::npos) {
                if(newline>65536 || !parse(pending.substr(0,newline))) {valid=false;break;}
                committed_bytes += newline+1;
                pending.erase(0,newline+1);
            }
            if(pending.size()>65536)valid=false;
        }
        if(input>=0)::close(input);
        if(!valid || (!active && !pending.empty())) return Status(ErrorCode::EInvalidConfig);
        if(active && !pending.empty()) {
            const int repair=::open(file.c_str(),O_WRONLY|O_CLOEXEC|O_NOFOLLOW);
            struct stat check{};
            const bool ok=repair>=0 && ::fstat(repair,&check)==0 && check.st_ino==st.st_ino &&
                check.st_dev==st.st_dev && ::ftruncate(repair,static_cast<off_t>(committed_bytes))==0 && ::fsync(repair)==0;
            if(repair>=0)::close(repair);
            if(!ok)return Status(ErrorCode::EInternal);
        }
        if(active)bytes_=committed_bytes;
    }
    fd_=::open(path_.c_str(),O_RDWR|O_APPEND|O_CREAT|O_CLOEXEC|O_NOFOLLOW,0600);
    const auto parent=std::filesystem::path(path_).parent_path();
    const int dir=::open(parent.c_str(),O_RDONLY|O_DIRECTORY|O_CLOEXEC|O_NOFOLLOW);
    const bool durable=fd_>=0 && dir>=0 && ::fsync(fd_)==0 && ::fsync(dir)==0;
    if(dir>=0)::close(dir);
    if(!durable)return Status(ErrorCode::EInternal);
    healthy_=true;
    return Status::Ok();
}
Result<uint64_t>
SafetyJournal::Consume(const std::string& boot,
                       const google::protobuf::RepeatedPtrField<ipc::StopOutcome>& events,
                       uint64_t source_high) {
    if (!healthy_)
        return Result<uint64_t>::Err(ErrorCode::EInternal);
    static const std::regex uuid("[0-9a-f]{8}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{12}");
    if (!std::regex_match(boot, uuid))
        return Result<uint64_t>::Err(ErrorCode::EInvalidRequest);
    auto high = Acknowledged(boot);
    if (source_high < high)
        return Result<uint64_t>::Ok(high);  // Reordered reliable/PUB snapshot.
    std::string append;
    uint64_t prior = 0;
    for (const auto& event : events) {
        if (!ValidEvent(event) || event.event_seq() <= prior || event.event_seq() > source_high) {
            healthy_ = false;
            return Result<uint64_t>::Err(ErrorCode::EInvalidRequest);
        }
        prior = event.event_seq();
        if (event.event_seq() <= high)
            continue;
        if (event.event_seq() != high + 1) {
            healthy_ = false;
            return Result<uint64_t>::Err(ErrorCode::EInvalidRequest);
        }
        const auto wire = event.SerializeAsString();
        append +=
            nlohmann::json{
                {"boot_id", boot},
                {"event", security::EncodeBase64(std::vector<uint8_t>(wire.begin(), wire.end()))}}
                .dump() +
            "\n";
        high = event.event_seq();
    }
    if (high != source_high || append.size() > max_bytes_) {
        healthy_ = false;
        return Result<uint64_t>::Err(ErrorCode::EInternal);
    }
    if (!append.empty()) {
        const auto rotated = RotateLog(path_, max_bytes_, days_, archive_quota_, true,
                                       bytes_ + append.size() > max_bytes_);
        if (!rotated.ok()) { healthy_ = false; return Result<uint64_t>::Err(ErrorCode::EInternal); }
        struct stat current{}, opened{};
        if (::stat(path_.c_str(), &current) != 0 || ::fstat(fd_, &opened) != 0) {
            healthy_ = false; return Result<uint64_t>::Err(ErrorCode::EInternal);
        }
        if(current.st_ino != opened.st_ino) {
            ::close(fd_);
            fd_ = ::open(path_.c_str(), O_RDWR|O_APPEND|O_CLOEXEC|O_NOFOLLOW);
            bytes_ = 0;
        }
    }
    if (!append.empty() && (!Write(fd_, append) || ::fsync(fd_) != 0)) {
        healthy_ = false;
        return Result<uint64_t>::Err(ErrorCode::EInternal);
    }
    bytes_ += append.size();
    acknowledged_[boot] = high;
    return Result<uint64_t>::Ok(high);
}
}  // namespace km3::core
