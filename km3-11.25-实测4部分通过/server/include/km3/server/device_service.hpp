#pragma once
#include <nlohmann/json.hpp>
#include <string>
#include <string_view>
namespace km3::server {
// Strict four-field envelopes for all WS control and lifecycle messages.
nlohmann::json ParseEnvelope(const std::string& text);
std::string Envelope(const std::string& type, const nlohmann::json& payload);
bool IsMessageUuidV4(std::string_view text);
bool IsCommandUuidV7(std::string_view text);
bool ValidHeartbeat(const nlohmann::json& payload);
bool ValidDeviceResult(const nlohmann::json& payload);
}  // namespace km3::server
