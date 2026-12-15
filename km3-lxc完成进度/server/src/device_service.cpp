#include "km3/server/device_service.hpp"
#include "km3/json_protocol.hpp"
#include "km3/security.hpp"
#include "km3/server/auth.hpp"
#include <stdexcept>
namespace km3::server {
namespace {
bool Uuid(std::string_view text, char version, bool uppercase) {
    if (text.size() != 36 || text[14] != version)
        return false;
    for (std::size_t i = 0; i < text.size(); ++i) {
        if (i == 8 || i == 13 || i == 18 || i == 23) {
            if (text[i] != '-')
                return false;
        } else if (!((text[i] >= '0' && text[i] <= '9') || (text[i] >= 'a' && text[i] <= 'f') ||
                     (uppercase && text[i] >= 'A' && text[i] <= 'F')))
            return false;
    }
    const char variant = text[19];
    return variant == '8' || variant == '9' || variant == 'a' || variant == 'b' ||
           (uppercase && (variant == 'A' || variant == 'B'));
}
}  // namespace
bool IsMessageUuidV4(std::string_view text) {
    return Uuid(text, '4', true);
}
bool IsCommandUuidV7(std::string_view text) {
    return Uuid(text, '7', false);
}
nlohmann::json ParseEnvelope(const std::string& text) {
    if (!protocol::IsStrictJson(text))
        throw std::invalid_argument("invalid JSON");
    auto e = nlohmann::json::parse(text);
    if (!e.is_object() || e.size() != 4 || !e.at("type").is_string() || !e.at("id").is_string() ||
        !IsMessageUuidV4(e.at("id").get<std::string>()) || !e.at("ts").is_string() ||
        !security::IsValidTimestamp(e.at("ts").get<std::string>()) || !e.at("payload").is_object())
        throw std::invalid_argument("invalid envelope");
    return e;
}
std::string Envelope(const std::string& type, const nlohmann::json& payload) {
    return nlohmann::json{{"type", type},
                          {"id", RandomUuidV4()},
                          {"ts", Timestamp(WallTimeMs())},
                          {"payload", payload}}
        .dump();
}
bool ValidHeartbeat(const nlohmann::json& p) {
    return p.is_object() && p.size() == 1 && p.contains("sequence") &&
           p.at("sequence").is_number_unsigned() &&
           p.at("sequence").get<std::uint64_t>() <= UINT32_MAX;
}
bool ValidDeviceResult(const nlohmann::json& p) {
    if (!p.contains("command_id") || !p["command_id"].is_string() || !p.contains("success") ||
        !p["success"].is_boolean() || !p.contains("data") || !p["data"].is_object())
        return false;
    const auto& d = p["data"];
    if (!d.contains("execution_state") || !d["execution_state"].is_string() ||
        !d.contains("completion_basis") || !d["completion_basis"].is_string())
        return false;
    const std::string execution = d["execution_state"], basis = d["completion_basis"];
    return p["success"].get<bool>()
               ? execution == "confirmed" && (basis == "write_ack" || basis == "feedback_reached")
               : (execution == "failed" || execution == "unknown") && basis == "unconfirmed";
}
}  // namespace km3::server
