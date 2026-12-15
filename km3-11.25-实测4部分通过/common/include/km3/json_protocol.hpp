#pragma once
#include "km3/security.hpp"
#include <string>
#include <string_view>

namespace km3::protocol {
struct SignedCommand {
    security::Command command;
    std::string sig_alg = security::kSignatureAlgorithm;
    std::string sig;
    bool estop = false;
    std::string message_id;  // Outer envelope UUIDv4, distinct from command_id.
    std::string message_ts;  // Outer RFC3339, distinct from signed command.ts.
};
// B/C JSON wrapper: {type,id(UUIDv4),ts(RFC3339),payload:{nine fields,sig_alg,sig}}.
// ESTOP requires command_type=estop and priority=1; it still requires verification.
Result<SignedCommand> ParseCommandEnvelope(std::string_view json);
Result<std::string> EncodeCommandEnvelope(const SignedCommand& command);
Result<std::string> EncodeAck(std::string_view message_id, std::string_view message_ts,
                              std::string_view command_id, bool accepted, ErrorCode error);
Result<ErrorCode> ParseErrorName(std::string_view name);
// Shared strict parser: duplicate keys and invalid Unicode are rejected at every depth.
// Exposed as text validation to keep nlohmann types out of the public API.
bool IsStrictJson(std::string_view json);
}  // namespace km3::protocol
