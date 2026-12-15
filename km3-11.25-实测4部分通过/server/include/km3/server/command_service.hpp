#pragma once
#include "km3/json_protocol.hpp"
#include "km3/server/storage.hpp"
#include <nlohmann/json.hpp>
#include <optional>
#include <string>
namespace km3::server {
struct CommandAdmission {
    unsigned http_status = 202;
    std::string error_code;
    std::optional<CommandRecord> command;
    bool inserted = false;
};
class CommandService {
public:
    explicit CommandService(Store& store, std::size_t queue_limit,
                            std::uint32_t timeout_max_ms = 60000,
                            std::uint32_t future_skew_ms = 30000)
        : store_(store), queue_limit_(queue_limit), timeout_max_ms_(timeout_max_ms),
          future_skew_ms_(future_skew_ms) {}
    CommandAdmission Submit(const std::string& original_envelope, std::int64_t user_id,
                            const std::string& expected_device, bool online);
    static nlohmann::json State(const CommandRecord& command);

private:
    Store& store_;
    std::size_t queue_limit_;
    std::uint32_t timeout_max_ms_, future_skew_ms_;
};
}  // namespace km3::server
