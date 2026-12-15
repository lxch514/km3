#pragma once
#include "km3/result.hpp"
#include "km3_ipc.pb.h"
#include <map>
#include <string>
namespace km3::core {
// Non-RT append-only receipt journal. ACK advances only after full write + fsync.
class SafetyJournal {
public:
    explicit SafetyJournal(std::string path, uint64_t max_bytes = 1048576,
                           uint32_t days = 30, uint64_t archive_quota = 67108864);
    ~SafetyJournal();
    Status Open();
    Result<uint64_t> Consume(const std::string& boot_id,
                             const google::protobuf::RepeatedPtrField<ipc::StopOutcome>& events,
                             uint64_t source_high_seq);
    uint64_t Acknowledged(const std::string& boot_id) const;
    bool Healthy() const;

private:
    std::string path_;
    int fd_ = -1;
    uint64_t bytes_ = 0, max_bytes_, archive_quota_;
    uint32_t days_;
    bool healthy_ = false;
    std::map<std::string, uint64_t> acknowledged_;
};
}  // namespace km3::core
