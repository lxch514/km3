#include "km3/json_protocol.hpp"
#include "km3/security.hpp"
#include <fstream>
#include <iostream>
#include <iterator>
#include <limits>
#include <nlohmann/json.hpp>
#include <sodium.h>

namespace {
int checks = 0;
int failures = 0;
void Check(bool passed, const std::string& label) {
    ++checks;
    if (!passed) {
        ++failures;
        std::cerr << "FAIL: " << label << '\n';
    }
}
std::vector<uint8_t> Hex(const std::string& text) {
    std::vector<uint8_t> out;
    for (size_t i = 0; i < text.size(); i += 2)
        out.push_back(static_cast<uint8_t>(std::stoul(text.substr(i, 2), nullptr, 16)));
    return out;
}
}  // namespace
int main() {
    using namespace km3;
    using namespace km3::security;
    using Json = nlohmann::json;
    std::ifstream file(KM3_SECURITY_VECTORS_PATH);
    Check(file.good(), "shared vector file opens");
    const auto empty_base64 = DecodeBase64("");
    Check(empty_base64.ok() && empty_base64.value().empty(),
          "empty base64 is decoded without null provider pointers");
    if (!file)
        return 1;
    Json vectors;
    file >> vectors;
    auto spki = DecodeBase64(vectors["p256"]["spki_der_base64"].get<std::string>()).value();
    const std::string key_id = vectors["p256"]["key_id"];
    Check(P256KeyId(spki).value() == key_id, "SPKI SHA256 lowercase fingerprint");
    for (const auto& v : vectors["commands"]) {
        const std::string name = v["name"];
        auto parsed = ParseSigningJson(v["input"].get<std::string>());
        Check(parsed.ok(), name + " parses");
        if (!parsed)
            continue;
        auto canonical = CanonicalizeCommand(parsed.value());
        Check(canonical.ok() && canonical.value() == v["canonical"], name + " RFC8785 bytes");
        const std::string sig = v["signature_base64"];
        auto der = DecodeBase64(sig).value();
        Check(VerifyP256(spki, canonical.value(), der).ok(), name + " fixed P256 signature");
        Check(VerifyCommand(parsed.value(), sig, {{key_id, spki}}).ok(), name + " authorized");
        Check(!VerifyCommand(parsed.value(), sig, {}).ok(), name + " unauthorized key");
        Check(!VerifyCommand(parsed.value(), sig, {{key_id, std::vector<uint8_t>{1}}}).ok(),
              name + " corrupt trusted key");
        auto tampered = parsed.value();
        tampered.params["injected"] = "changed";
        Check(!VerifyCommand(tampered, sig, {{key_id, spki}}).ok(), name + " tamper rejected");
        der.back() ^= 1;
        Check(!VerifyP256(spki, canonical.value(), der).ok(), name + " wrong signature");
        der = DecodeBase64(sig).value();
        der.push_back(0);
        Check(!VerifyP256(spki, canonical.value(), der).ok(), name + " trailing signature bytes");
        Check(!VerifyP256(spki, canonical.value(), {0x30, 0x06, 0x02, 0x01, 0x00, 0x02, 0x01, 0x00})
                   .ok(),
              name + " zero R/S");
        protocol::SignedCommand envelope{parsed.value(),
                                         kSignatureAlgorithm,
                                         sig,
                                         parsed.value().command_type == "estop",
                                         "550e8400-e29b-41d4-a716-446655440000",
                                         "2026-11-06T05:06:07Z"};
        auto invalid_unicode_envelope = envelope;
        invalid_unicode_envelope.sig = std::string("\xed\xa0\x80", 3);
        Check(!protocol::EncodeCommandEnvelope(invalid_unicode_envelope).ok(),
              name + " encoder rejects invalid Unicode");
        auto encoded = protocol::EncodeCommandEnvelope(envelope);
        Check(encoded.ok(), name + " envelope encodes");
        auto decoded = protocol::ParseCommandEnvelope(encoded.value());
        Check(decoded.ok() &&
                  CanonicalizeCommand(decoded.value().command).value() == canonical.value(),
              name + " wrapper lossless");
        Check(decoded.value().message_id == envelope.message_id &&
                  decoded.value().message_ts == envelope.message_ts,
              name + " outer metadata preserved independently");
        auto metadata = Json::parse(encoded.value());
        metadata.erase("id");
        Check(!protocol::ParseCommandEnvelope(metadata.dump()).ok(),
              name + " missing envelope ID rejected");
        metadata = Json::parse(encoded.value());
        metadata["ts"] = 123;
        Check(!protocol::ParseCommandEnvelope(metadata.dump()).ok(),
              name + " numeric envelope ts rejected");
        metadata = Json::parse(encoded.value());
        metadata["id"] = "not-uuid";
        Check(!protocol::ParseCommandEnvelope(metadata.dump()).ok(),
              name + " bad envelope ID rejected");
        auto bad = Json::parse(encoded.value());
        bad["payload"]["sig_alg"] = "Ed25519";
        Check(!protocol::ParseCommandEnvelope(bad.dump()).ok(),
              name + " algorithm downgrade rejected");
        bad = Json::parse(encoded.value());
        bad["type"] = envelope.estop ? "command" : "estop";
        Check(!protocol::ParseCommandEnvelope(bad.dump()).ok(), name + " ESTOP type mismatch");
    }
    {
        auto relay = ParseSigningJson(vectors["commands"][0]["input"].get<std::string>()).value();
        relay.command_type = "relay.set_channel";
        relay.params = {{"target_id", "relay.main"}, {"channel", "17"}, {"enabled", "true"}};
        auto canonical = CanonicalizeCommand(relay);
        Check(canonical.ok(), "relay command uses existing canonical signing contract");
        Check(Json::parse(canonical.value()).size() == 9, "relay retains nine signed fields");
        Check(!VerifyCommand(relay, vectors["commands"][0]["signature_base64"].get<std::string>(), {{key_id, spki}}).ok(),
              "changed command type cannot reuse old signature");
        relay.command_type = "relay.arbitrary";
        Check(!CanonicalizeCommand(relay).ok(), "unknown relay operation rejected");
    }
    for (const auto& v : vectors["invalid_commands"])
        Check(!CanonicalizeSigningJson(v["input"].get<std::string>()).ok(),
              v["name"].get<std::string>());
    for (const auto& v : vectors["invalid_base64"])
        Check(!DecodeBase64(v.get<std::string>()).ok(), "invalid base64 " + v.get<std::string>());
    for (const auto& v : vectors["invalid_p256_signatures"])
        Check(!VerifyP256(spki, vectors["commands"][0]["canonical"].get<std::string>(),
                          DecodeBase64(v["base64"].get<std::string>()).value())
                   .ok(),
              v["name"].get<std::string>());
    auto trailing = spki;
    trailing.push_back(0);
    Check(!P256KeyId(trailing).ok(), "trailing SPKI DER rejected");
    Check(!P256KeyId({0x30, 0}).ok(), "invalid SPKI rejected");
    Check(!P256KeyId(
               DecodeBase64(vectors["p256"]["wrong_curve_spki_base64"].get<std::string>()).value())
               .ok(),
          "P384 rejected");
    Check(!P256KeyId(
               DecodeBase64(vectors["p256"]["explicit_parameters_spki_base64"].get<std::string>())
                   .value())
               .ok(),
          "explicit EC parameters rejected");
    const auto raw = vectors["commands"][0]["input"].get<std::string>();
    for (const auto& invalid : {std::string("\xc0\x80", 2), std::string("\xed\xa0\x80", 3),
                                std::string("\xf4\x90\x80\x80", 4)}) {
        auto malformed = raw;
        malformed.insert(malformed.find("fixture"), invalid);
        Check(!ParseSigningJson(malformed).ok(), "invalid raw UTF8 rejected");
    }
    const auto& auth = vectors["auth"];
    auto nonce = Hex(auth["nonce_hex"]), public_key = Hex(auth["public_key_hex"]);
    auto message = AuthenticationInput(auth["device_id"].get<std::string>(), nonce,
                                       auth["ts"].get<std::string>());
    Check(message.ok() && message.value() == Hex(auth["input_hex"]),
          "F4 exact domain-separated UTF8/raw nonce bytes");
    auto signature = Hex(auth["signature_hex"]);
    Check(VerifyEd25519(public_key, message.value(), signature).ok(), "F4 fixed Ed25519 signature");
    auto seed = Hex(auth["fixture_seed_hex"]);
    std::vector<uint8_t> secret(crypto_sign_SECRETKEYBYTES),
        derived_public(crypto_sign_PUBLICKEYBYTES);
    Check(sodium_init() >= 0 &&
              crypto_sign_seed_keypair(derived_public.data(), secret.data(), seed.data()) == 0,
          "offline fixture key derivation");
    Check(derived_public == public_key && SignEd25519(secret, message.value()).value() == signature,
          "F4 Ed25519 known answer signing");
    sodium_memzero(secret.data(), secret.size());
    signature[0] ^= 1;
    Check(!VerifyEd25519(public_key, message.value(), signature).ok(), "bad Ed25519 signature");
    nonce.pop_back();
    Check(!AuthenticationInput("fixture", nonce, "2026-11-06T00:00:00Z").ok(),
          "nonce must be 32 raw bytes");
    Check(
        !AuthenticationInput(std::string("a\0b", 3), Hex(auth["nonce_hex"]), "2026-11-06T00:00:00Z")
             .ok(),
        "NUL auth ID rejected");
    Check(protocol::EncodeAck("550e8400-e29b-41d4-a716-446655440000", "2026-11-06T00:00:00Z", "c",
                              false, ErrorCode::EUnauthorized)
                  .value()
                  .find("EUNAUTHORIZED") != std::string::npos,
          "ACK enum error name");
    Check(!protocol::EncodeAck("550e8400-e29b-41d4-a716-446655440000", "2026-11-06T00:00:00Z", "c",
                               true, ErrorCode::EUnauthorized)
               .ok(),
          "ACK inconsistent status rejected");
    Check(protocol::ParseErrorName("EBUSY_LOCAL_AUTHORITY").value() ==
              ErrorCode::EBusyLocalAuthority,
          "shared error map");
    Check(!protocol::ParseErrorName("PRIVATE_ERROR").ok(), "unknown error rejected");
    Check(!protocol::IsStrictJson("{\"x\":{\"a\":1,\"a\":2}}") &&
              !protocol::IsStrictJson("{\"x\":\"\\ud800\"}"),
          "nested duplicate and lone surrogate rejected");
    Command bounds;
    bounds.timeout_ms = 60000;
    bounds.ts = "1970-01-01T00:00:30.000Z";
    Check(ValidateOrdinaryCommandTimeBounds(bounds, 0).ok(), "future skew inclusive boundary");
    Check(!ValidateOrdinaryCommandTimeBounds(bounds, -1).ok(), "future skew one ms over");
    bounds.timeout_ms = 60001;
    Check(!ValidateOrdinaryCommandTimeBounds(bounds, 0).ok(), "timeout max rejected");
    bounds.timeout_ms = UINT32_MAX;
    Check(ValidateOrdinaryCommandTimeBounds(bounds, 0, UINT32_MAX).ok(), "configured uint32 timeout");
    bounds.timeout_ms = 1;
    Check(ValidateOrdinaryCommandTimeBounds(bounds, std::numeric_limits<std::int64_t>::max()).ok(),
          "wall plus skew saturates without overflow");
    Check(!ValidateOrdinaryCommandTimeBounds(bounds, std::numeric_limits<std::int64_t>::min()).ok(),
          "extreme past wall cannot wrap future check");
    bounds.ts = "1970-01-01T08:00:30.000999+08:00";
    Check(ValidateOrdinaryCommandTimeBounds(bounds, 0).ok(), "offset and sub-ms bounds parse");
    bounds.ts = "1969-12-31T23:59:59Z";
    Check(ValidateOrdinaryCommandTimeBounds(bounds, 0, 1, 0).ok(), "helper does not impose expiry");
    bounds.ts = "2026-02-30T00:00:00Z";
    Check(!ValidateOrdinaryCommandTimeBounds(bounds, 0).ok(), "bounds rejects invalid calendar");
    std::cout << checks << " checks, " << failures << " failures\n";
    return failures == 0 ? 0 : 1;
}
