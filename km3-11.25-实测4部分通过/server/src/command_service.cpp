#include "km3/server/command_service.hpp"
#include "km3/server/auth.hpp"
#include "km3/security.hpp"
#include "km3/server/device_service.hpp"
namespace km3::server {
CommandAdmission CommandService::Submit(const std::string& original_envelope, std::int64_t user_id,
                                        const std::string& expected_device, bool online) {
    CommandAdmission out;
    const auto parsed = protocol::ParseCommandEnvelope(original_envelope);
    if (!parsed) {
        out.http_status = 400;
        out.error_code = "EINVALID_REQUEST";
        return out;
    }
    const auto& c = parsed.value().command;
    if (c.device_id != expected_device || !IsCommandUuidV7(c.command_id)) {
        out.http_status = 400;
        out.error_code = "EINVALID_REQUEST";
        return out;
    }
    const auto timestamp = ParseTimestampMs(c.ts);
    if (!timestamp) {
        out.http_status = 400;
        out.error_code = "EINVALID_REQUEST";
        return out;
    }
    // Preserve duplicate replies even after policy tightens; no new admission occurs.
    const auto existing = store_.FindCommand(c.command_id);
    if (!existing && c.command_type != "estop" && c.command_type != "motion.stop" &&
        !security::ValidateOrdinaryCommandTimeBounds(c, WallTimeMs(), timeout_max_ms_,
                                                     future_skew_ms_)) {
        out.http_status = 400;
        out.error_code = "EINVALID_REQUEST";
        return out;
    }
    CommandRecord record;
    record.command_id = c.command_id;
    record.device_id = c.device_id;
    record.user_id = user_id;
    record.command_type = c.command_type;
    record.envelope = original_envelope;
    record.priority = static_cast<int>(c.priority);
    record.timeout_at_ms = *timestamp + c.timeout_ms;
    record.status = c.priority == 1 ? "pending" : "queued";
    if (record.timeout_at_ms <= WallTimeMs()) {
        record.status = "failed";
        record.error_code = "ECOMMAND_TIMEOUT";
    } else if (!online && c.priority <= 2) {
        record.status = "failed";
        record.error_code = "EDEVICE_OFFLINE";
    }
    switch (store_.InsertCommand(record, queue_limit_)) {
    case InsertCommandResult::Conflict:
        out.http_status = 409;
        out.error_code = "ECONFIG_CONFLICT";
        return out;
    case InsertCommandResult::QueueFull:
        out.http_status = 429;
        out.error_code = "ERATE_LIMIT";
        return out;
    case InsertCommandResult::Duplicate:
        out.http_status = 200;
        break;
    case InsertCommandResult::Inserted:
        out.inserted = true;
        break;
    }
    out.command = store_.FindCommand(c.command_id);
    return out;
}
nlohmann::json CommandService::State(const CommandRecord& command) {
    nlohmann::json state = {{"command_id", command.command_id},
                            {"status", command.status},
                            {"ts", Timestamp(WallTimeMs())}};
    if (command.result_json != "null" && !command.result_json.empty())
        state["result"] = nlohmann::json::parse(command.result_json);
    if (!command.error_code.empty())
        state["error_code"] = command.error_code;
    return state;
}
}  // namespace km3::server
