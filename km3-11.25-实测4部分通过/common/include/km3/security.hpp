#pragma once

// Non-RT only: allocates, parses JSON, and calls cryptographic providers.
#include "km3/result.hpp"
#include <cstdint>
#include <map>
#include <string>
#include <string_view>
#include <vector>

namespace km3::security {
inline constexpr const char* kSignatureAlgorithm = "ECDSA_P256_SHA256_DER";

struct Command {
    std::string device_id;
    std::string command_id;
    std::string command_type;
    std::map<std::string, std::string> params;
    uint32_t priority = 0;
    uint32_t timeout_ms = 0;
    std::string ts;
    // Decimal JSON string, 1..UINT64_MAX. Never converted through floating point.
    std::string command_seq;
    std::string key_id;
};

// RFC8785 for the COMPLETE command signing schema only, not arbitrary JSON.
// Exactly nine fields; params values are strings; numeric fields are bounded integers.
// Rejects duplicate keys, malformed Unicode, wrong types, and unsupported schema.
Result<Command> ParseSigningJson(std::string_view json);
Result<std::string> CanonicalizeCommand(const Command& command);
Result<std::string> CanonicalizeSigningJson(std::string_view json);
bool IsValidTimestamp(std::string_view ts);
// Admission policy only; never part of signing/canonicalization. Caller bypasses STOP.
Status ValidateOrdinaryCommandTimeBounds(const Command& command, std::int64_t now_wall_ms,
                                        std::uint32_t timeout_max_ms = 60000,
                                        std::uint32_t future_skew_ms = 30000);
Result<std::vector<uint8_t>> DecodeBase64(std::string_view encoded);
std::string EncodeBase64(const std::vector<uint8_t>& bytes);
// Accepts only complete canonical SPKI DER containing a named P-256 EC public key.
Result<std::string> P256KeyId(const std::vector<uint8_t>& spki_der);
Status VerifyP256(const std::vector<uint8_t>& spki_der, std::string_view message,
                  const std::vector<uint8_t>& signature_der);
// Authorization is explicit: caller supplies locally trusted key_id -> SPKI DER.
Status VerifyCommand(const Command& command, std::string_view signature_base64,
                     const std::map<std::string, std::vector<uint8_t>>& authorized_keys);
Result<std::vector<uint8_t>> AuthenticationInput(std::string_view device_id,
                                                 const std::vector<uint8_t>& nonce,
                                                 std::string_view ts);
// Keys are raw libsodium key material. No file/network/key provisioning side effects.
Result<std::vector<uint8_t>> SignEd25519(const std::vector<uint8_t>& secret_key,
                                         const std::vector<uint8_t>& message);
Status VerifyEd25519(const std::vector<uint8_t>& public_key, const std::vector<uint8_t>& message,
                     const std::vector<uint8_t>& signature);
}  // namespace km3::security
