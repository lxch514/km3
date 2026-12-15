#include "km3/json_protocol.hpp"
#include <nlohmann/json.hpp>
#include <regex>

namespace km3::security {
bool ParseStrictJson(std::string_view text, nlohmann::json* output);
}
namespace km3::protocol {
namespace {
using Json = nlohmann::json;
bool MessageId(std::string_view id) {
    static const std::regex uuid(
        "[0-9a-fA-F]{8}-[0-9a-fA-F]{4}-4[0-9a-fA-F]{3}-[89aAbB][0-9a-fA-F]{3}-[0-9a-fA-F]{12}");
    return std::regex_match(id.begin(), id.end(), uuid);
}
}  // namespace
bool IsStrictJson(std::string_view text) {
    Json json;
    return security::ParseStrictJson(text, &json);
}
Result<SignedCommand> ParseCommandEnvelope(std::string_view text) {
    Json root;
    if (!security::ParseStrictJson(text, &root) || !root.is_object() || root.size() != 4 ||
        !root.contains("type") || !root["type"].is_string() || !root.contains("payload") ||
        !root["payload"].is_object() || !root.contains("id") || !root["id"].is_string() ||
        !MessageId(root["id"].get<std::string>()) || !root.contains("ts") ||
        !root["ts"].is_string() || !security::IsValidTimestamp(root["ts"].get<std::string>()))
        return Result<SignedCommand>::Err(ErrorCode::EInvalidRequest);
    const auto type = root["type"].get<std::string>();
    if (type != "command" && type != "estop")
        return Result<SignedCommand>::Err(ErrorCode::EInvalidRequest);
    auto payload = root["payload"];
    if (payload.size() != 11 || !payload.contains("sig_alg") || !payload["sig_alg"].is_string() ||
        payload["sig_alg"] != security::kSignatureAlgorithm || !payload.contains("sig") ||
        !payload["sig"].is_string())
        return Result<SignedCommand>::Err(ErrorCode::EInvalidRequest);
    SignedCommand result;
    result.message_id = root["id"].get<std::string>();
    result.message_ts = root["ts"].get<std::string>();
    result.sig = payload["sig"].get<std::string>();
    auto signature = security::DecodeBase64(result.sig);
    if (!signature || signature.value().empty())
        return Result<SignedCommand>::Err(ErrorCode::EInvalidRequest);
    payload.erase("sig");
    payload.erase("sig_alg");
    auto command = security::ParseSigningJson(payload.dump());
    if (!command)
        return Result<SignedCommand>::Err(command.code());
    result.command = std::move(command.value());
    result.estop = type == "estop";
    if ((result.estop != (result.command.command_type == "estop")) ||
        (result.estop && result.command.priority != 1))
        return Result<SignedCommand>::Err(ErrorCode::EInvalidRequest);
    return Result<SignedCommand>::Ok(std::move(result));
}
Result<std::string> EncodeCommandEnvelope(const SignedCommand& command) {
    try {
        auto canonical = security::CanonicalizeCommand(command.command);
        if (!canonical)
            return canonical;
        auto payload = Json::parse(canonical.value());
        payload["sig_alg"] = command.sig_alg;
        payload["sig"] = command.sig;
        const std::string text = Json{
            {"type", command.estop ? "estop" : "command"},
            {"id", command.message_id},
            {"ts", command.message_ts},
            {"payload", payload}}.dump();
        auto parsed = ParseCommandEnvelope(text);
        return parsed ? Result<std::string>::Ok(text) : Result<std::string>::Err(parsed.code());

    } catch (const Json::exception&) {
        return Result<std::string>::Err(ErrorCode::EInvalidRequest);
    }
}
Result<std::string> EncodeAck(std::string_view message_id, std::string_view message_ts,
                              std::string_view id, bool accepted, ErrorCode error) {
    if (!MessageId(message_id) || !security::IsValidTimestamp(message_ts) || id.empty() ||
        (accepted && error != ErrorCode::Ok) || (!accepted && error == ErrorCode::Ok))
        return Result<std::string>::Err(ErrorCode::EInvalidRequest);
    auto name = ParseErrorName(ToString(error));
    if (!name)
        return Result<std::string>::Err(ErrorCode::EInvalidRequest);
    try {
        Json payload = {{"command_id", id}, {"accepted", accepted}};
        if (!accepted)
            payload["error_code"] = ToString(error);
        return Result<std::string>::Ok(
            Json{{"type", "ack"}, {"id", message_id}, {"ts", message_ts}, {"payload", payload}}
                .dump());
    } catch (const Json::exception&) {
        return Result<std::string>::Err(ErrorCode::EInvalidRequest);
    }
}
Result<ErrorCode> ParseErrorName(std::string_view name) {
    // Reuse the authoritative enum and ToString, not a competing error registry.
    for (const auto code : {ErrorCode::Ok,
                            ErrorCode::EInternal,
                            ErrorCode::EInvalidRequest,
                            ErrorCode::EUnauthorized,
                            ErrorCode::EPermission,
                            ErrorCode::ENotFound,
                            ErrorCode::ERateLimit,
                            ErrorCode::EDeviceOffline,
                            ErrorCode::EDeviceBusy,
                            ErrorCode::EDeviceError,
                            ErrorCode::ECommandTimeout,
                            ErrorCode::ECommandRejected,
                            ErrorCode::EBusyLocalAuthority,
                            ErrorCode::EFirmwareNotFound,
                            ErrorCode::EIncompatibleVersion,
                            ErrorCode::EDownloadFailed,
                            ErrorCode::EInstallFailed,
                            ErrorCode::EVerifyFailed,
                            ErrorCode::ERollbackDenied,
                            ErrorCode::EInvalidConfig,
                            ErrorCode::EConfigConflict,
                            ErrorCode::EInviteExpired,
                            ErrorCode::EInviteUsed,
                            ErrorCode::EEmailExists,
                            ErrorCode::ETokenInvalid}) {
        if (name == ToString(code))
            return Result<ErrorCode>::Ok(code);
    }
    return Result<ErrorCode>::Err(ErrorCode::EInvalidRequest);
}
}  // namespace km3::protocol
