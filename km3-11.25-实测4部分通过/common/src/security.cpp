#include "km3/security.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <memory>
#include <nlohmann/json.hpp>
#include <openssl/ec.h>
#include <openssl/ecdsa.h>
#include <openssl/evp.h>
#include <openssl/sha.h>
#include <openssl/x509.h>
#include <set>
#include <sodium.h>

namespace km3::security {
namespace {
using Json = nlohmann::json;
using Key = std::unique_ptr<EVP_PKEY, decltype(&EVP_PKEY_free)>;
bool Utf16(std::string_view input, std::vector<uint16_t>* units = nullptr) {
    for (size_t i = 0; i < input.size();) {
        uint32_t cp = static_cast<uint8_t>(input[i++]);
        unsigned extra = 0;
        uint32_t minimum = 0;
        if (cp < 0x80) {
        } else if (cp >= 0xc2 && cp <= 0xdf) {
            cp &= 0x1f;
            extra = 1;
            minimum = 0x80;
        } else if (cp >= 0xe0 && cp <= 0xef) {
            cp &= 0x0f;
            extra = 2;
            minimum = 0x800;
        } else if (cp >= 0xf0 && cp <= 0xf4) {
            cp &= 7;
            extra = 3;
            minimum = 0x10000;
        } else
            return false;
        if (i + extra > input.size())
            return false;
        for (unsigned j = 0; j < extra; ++j) {
            const auto byte = static_cast<uint8_t>(input[i++]);
            if ((byte & 0xc0) != 0x80)
                return false;
            cp = (cp << 6) | (byte & 0x3f);
        }
        if (cp < minimum || cp > 0x10ffff || (cp >= 0xd800 && cp <= 0xdfff))
            return false;
        if (units) {
            if (cp <= 0xffff)
                units->push_back(static_cast<uint16_t>(cp));
            else {
                cp -= 0x10000;
                units->push_back(0xd800 + (cp >> 10));
                units->push_back(0xdc00 + (cp & 0x3ff));
            }
        }
    }
    return true;
}
std::string Quote(const std::string& value) {
    // Caller validates Unicode; nlohmann's string escaping matches RFC8785 3.2.2.2.
    return Json(value).dump(-1, ' ', false, Json::error_handler_t::strict);
}
bool Sequence(std::string_view seq) {
    constexpr std::string_view maximum = "18446744073709551615";
    return !seq.empty() && seq.front() >= '1' && seq.front() <= '9' &&
           seq.find_first_not_of("0123456789") == std::string_view::npos &&
           (seq.size() < maximum.size() || (seq.size() == maximum.size() && seq <= maximum));
}
bool KeyId(std::string_view id) {
    return id.size() == 64 && id.find_first_not_of("0123456789abcdef") == std::string_view::npos;
}
bool CommandType(std::string_view type) {
    static const std::set<std::string_view> types = {
        "climb.set_velocity",  "motion.stop",          "suspension.set_position",
        "thruster.set_output", "lift.set_position",    "brush.set_enabled",
        "suction.set_enabled", "airknife.set_enabled", "estop", "estop.clear",
        "config.update",       "device.reboot", "relay.set_channel"};
    return types.count(type) != 0;
}
bool Validate(const Command& c) {
    if (c.device_id.empty() || c.command_id.empty() || !CommandType(c.command_type) ||
        c.priority < 1 || c.priority > 5 || c.timeout_ms == 0 || !IsValidTimestamp(c.ts) ||
        !Sequence(c.command_seq) || !KeyId(c.key_id))
        return false;
    for (const auto* s : {&c.device_id, &c.command_id, &c.command_type, &c.ts})
        if (!Utf16(*s))
            return false;
    for (const auto& [key, value] : c.params)
        if (!Utf16(key) || !Utf16(value))
            return false;
    return true;
}
Key ParseKey(const std::vector<uint8_t>& der) {
    Key key(nullptr, EVP_PKEY_free);
    if (der.empty())
        return key;
    const auto* cursor = der.data();
    key.reset(d2i_PUBKEY(nullptr, &cursor, static_cast<long>(der.size())));
    if (!key || cursor != der.data() + der.size() || EVP_PKEY_base_id(key.get()) != EVP_PKEY_EC)
        return Key(nullptr, EVP_PKEY_free);
    const EC_KEY* ec = EVP_PKEY_get0_EC_KEY(key.get());
    if (!ec || EC_GROUP_get_curve_name(EC_KEY_get0_group(ec)) != NID_X9_62_prime256v1 ||
        EC_GROUP_get_asn1_flag(EC_KEY_get0_group(ec)) != OPENSSL_EC_NAMED_CURVE ||
        EC_KEY_check_key(ec) != 1)
        return Key(nullptr, EVP_PKEY_free);
    const int length = i2d_PUBKEY(key.get(), nullptr);
    std::vector<uint8_t> canonical(static_cast<size_t>(std::max(length, 0)));
    auto* out = canonical.data();
    if (length <= 0 || i2d_PUBKEY(key.get(), &out) != length || canonical != der)
        return Key(nullptr, EVP_PKEY_free);
    return key;
}
bool StrictSignature(const std::vector<uint8_t>& der) {
    if (der.empty())
        return false;
    const auto* cursor = der.data();
    std::unique_ptr<ECDSA_SIG, decltype(&ECDSA_SIG_free)> sig(
        d2i_ECDSA_SIG(nullptr, &cursor, static_cast<long>(der.size())), ECDSA_SIG_free);
    if (!sig || cursor != der.data() + der.size())
        return false;
    int length = i2d_ECDSA_SIG(sig.get(), nullptr);
    std::vector<uint8_t> canonical(static_cast<size_t>(std::max(length, 0)));
    auto* out = canonical.data();
    return length > 0 && i2d_ECDSA_SIG(sig.get(), &out) == length && canonical == der;
}
bool BoundedInteger(const Json& value, uint32_t maximum, uint32_t* out) {
    if (!value.is_number())
        return false;
    if (value.is_number_unsigned()) {
        const auto n = value.get<uint64_t>();
        if (n < 1 || n > maximum)
            return false;
        *out = static_cast<uint32_t>(n);
        return true;
    }
    const auto n = value.get<double>();
    if (!std::isfinite(n) || n < 1 || n > maximum || std::floor(n) != n)
        return false;
    *out = static_cast<uint32_t>(n);
    return true;
}
}  // namespace

// Internal shared parser used by JSON wrapper. Returns null on every invalid input.
bool ParseStrictJson(std::string_view text, nlohmann::json* output) {
    std::vector<std::set<std::string>> keys;
    bool valid = Utf16(text);
    try {
        auto callback = [&](int, Json::parse_event_t event, Json& parsed) {
            if (event == Json::parse_event_t::object_start)
                keys.emplace_back();
            if (event == Json::parse_event_t::key &&
                !keys.back().insert(parsed.get<std::string>()).second)
                valid = false;
            if (event == Json::parse_event_t::object_end)
                keys.pop_back();
            return true;
        };
        *output = Json::parse(text.begin(), text.end(), callback);
    } catch (const Json::exception&) {
        return false;
    }
    return valid;
}

bool IsValidTimestamp(std::string_view s) {
    // RFC3339 syntax/calendar validation; preserve the exact original UTF-8 text.
    if (s.size() < 20)
        return false;
    auto number = [&](size_t pos, size_t n) {
        int v = 0;
        if (pos + n > s.size())
            return -1;
        for (size_t i = pos; i < pos + n; ++i) {
            if (s[i] < '0' || s[i] > '9')
                return -1;
            v = v * 10 + s[i] - '0';
        }
        return v;
    };
    if (s[4] != '-' || s[7] != '-' || (s[10] != 'T' && s[10] != 't') || s[13] != ':' ||
        s[16] != ':')
        return false;
    int year = number(0, 4), month = number(5, 2), day = number(8, 2);
    int hour = number(11, 2), minute = number(14, 2), second = number(17, 2);
    const int days[] = {0, 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    if (year < 0 || month < 1 || month > 12 || day < 1 || hour < 0 || hour > 23 || minute < 0 ||
        minute > 59 || second < 0 || second > 60)
        return false;
    const bool leap = year % 4 == 0 && (year % 100 != 0 || year % 400 == 0);
    if (day > days[month] + (month == 2 && leap ? 1 : 0))
        return false;
    size_t pos = 19;
    if (s[pos] == '.') {
        ++pos;
        const auto start = pos;
        while (pos < s.size() && s[pos] >= '0' && s[pos] <= '9') ++pos;
        if (pos == start || pos == s.size())
            return false;
    }
    if ((s[pos] == 'Z' || s[pos] == 'z') && pos + 1 == s.size())
        return true;
    return (s[pos] == '+' || s[pos] == '-') && pos + 6 == s.size() && s[pos + 3] == ':' &&
           number(pos + 1, 2) >= 0 && number(pos + 1, 2) <= 23 && number(pos + 4, 2) >= 0 &&
           number(pos + 4, 2) <= 59;
}

Status ValidateOrdinaryCommandTimeBounds(const Command& c, std::int64_t now_wall_ms,
                                        std::uint32_t timeout_max_ms,
                                        std::uint32_t future_skew_ms) {
    if (c.timeout_ms == 0 || c.timeout_ms > timeout_max_ms || !IsValidTimestamp(c.ts))
        return Status(ErrorCode::EInvalidRequest);
    // Gregorian civil date to Unix days. All RFC3339 years fit int64 milliseconds.
    const auto number = [&](std::size_t p, std::size_t n) {
        int v = 0;
        for (std::size_t i = p; i < p + n; ++i) v = v * 10 + c.ts[i] - '0';
        return v;
    };
    int year = number(0, 4), month = number(5, 2);
    year -= month <= 2;
    const int era = (year >= 0 ? year : year - 399) / 400;
    const int yoe = year - era * 400;
    const int doy = (153 * (month + (month > 2 ? -3 : 9)) + 2) / 5 + number(8, 2) - 1;
    const std::int64_t days = static_cast<std::int64_t>(era) * 146097 +
                             yoe * 365 + yoe / 4 - yoe / 100 + doy - 719468;
    std::size_t pos = 19;
    int fraction = 0;
    if (c.ts[pos] == '.') {
        ++pos;
        int scale = 100;
        while (c.ts[pos] >= '0' && c.ts[pos] <= '9') {
            fraction += (c.ts[pos++] - '0') * scale;
            scale /= 10;
        }
    }
    int offset = 0;
    if (c.ts[pos] == '+' || c.ts[pos] == '-')
        offset = (c.ts[pos] == '+' ? 1 : -1) *
                 (number(pos + 1, 2) * 60 + number(pos + 4, 2)) * 60;
    const std::int64_t timestamp =
        (days * 86400 + number(11, 2) * 3600 + number(14, 2) * 60 + number(17, 2) - offset) *
            1000 + fraction;
    if (timestamp > std::numeric_limits<std::int64_t>::max() - c.timeout_ms)
        return Status(ErrorCode::EInvalidRequest);
    // Saturate instead of overflowing either wall+skew or timestamp-wall.
    const auto latest = now_wall_ms > std::numeric_limits<std::int64_t>::max() - future_skew_ms
                            ? std::numeric_limits<std::int64_t>::max()
                            : now_wall_ms + future_skew_ms;
    return timestamp <= latest ? Status::Ok() : Status(ErrorCode::EInvalidRequest);
}

Result<Command> ParseSigningJson(std::string_view text) {
    Json j;
    if (!ParseStrictJson(text, &j) || !j.is_object() || j.size() != 9)
        return Result<Command>::Err(ErrorCode::EInvalidRequest);
    Command c;
    try {
        for (const auto* key :
             {"device_id", "command_id", "command_type", "ts", "command_seq", "key_id"})
            if (!j.at(key).is_string())
                return Result<Command>::Err(ErrorCode::EInvalidRequest);
        c.device_id = j.at("device_id").get<std::string>();
        c.command_id = j.at("command_id").get<std::string>();
        c.command_type = j.at("command_type").get<std::string>();
        c.ts = j.at("ts").get<std::string>();
        c.command_seq = j.at("command_seq").get<std::string>();
        c.key_id = j.at("key_id").get<std::string>();
        if (!j.at("params").is_object())
            return Result<Command>::Err(ErrorCode::EInvalidRequest);
        for (auto it = j.at("params").begin(); it != j.at("params").end(); ++it) {
            if (!it.value().is_string())
                return Result<Command>::Err(ErrorCode::EInvalidRequest);
            c.params.emplace(it.key(), it.value().get<std::string>());
        }
        if (!BoundedInteger(j.at("priority"), 5, &c.priority) ||
            !BoundedInteger(j.at("timeout_ms"), UINT32_MAX, &c.timeout_ms) || !Validate(c))
            return Result<Command>::Err(ErrorCode::EInvalidRequest);
    } catch (const Json::exception&) {
        return Result<Command>::Err(ErrorCode::EInvalidRequest);
    }
    return Result<Command>::Ok(std::move(c));
}
Result<std::string> CanonicalizeCommand(const Command& c) {
    if (!Validate(c))
        return Result<std::string>::Err(ErrorCode::EInvalidRequest);
    std::vector<std::pair<std::vector<uint16_t>, std::pair<std::string, std::string>>> sorted;
    for (const auto& entry : c.params) {
        std::vector<uint16_t> units;
        Utf16(entry.first, &units);
        sorted.push_back({std::move(units), entry});
    }
    std::sort(sorted.begin(), sorted.end(),
              [](const auto& a, const auto& b) { return a.first < b.first; });
    std::string params = "{";
    for (const auto& entry : sorted) {
        if (params.size() > 1)
            params += ',';
        params += Quote(entry.second.first) + ':' + Quote(entry.second.second);
    }
    params += '}';
    return Result<std::string>::Ok(
        "{\"command_id\":" + Quote(c.command_id) + ",\"command_seq\":" + Quote(c.command_seq) +
        ",\"command_type\":" + Quote(c.command_type) + ",\"device_id\":" + Quote(c.device_id) +
        ",\"key_id\":" + Quote(c.key_id) + ",\"params\":" + params +
        ",\"priority\":" + std::to_string(c.priority) +
        ",\"timeout_ms\":" + std::to_string(c.timeout_ms) + ",\"ts\":" + Quote(c.ts) + "}");
}
Result<std::string> CanonicalizeSigningJson(std::string_view text) {
    auto command = ParseSigningJson(text);
    return command ? CanonicalizeCommand(command.value())
                   : Result<std::string>::Err(command.code());
}
Result<std::vector<uint8_t>> DecodeBase64(std::string_view encoded) {
    // libsodium requires a non-null destination even when the decoded length is zero.
    if (encoded.empty())
        return Result<std::vector<uint8_t>>::Ok({});
    std::vector<uint8_t> bytes(encoded.size());
    size_t length = 0;
    const char* end = nullptr;
    if (sodium_init() < 0 ||
        sodium_base642bin(bytes.data(), bytes.size(), encoded.data(), encoded.size(), nullptr,
                          &length, &end, sodium_base64_VARIANT_ORIGINAL) != 0 ||
        end != encoded.data() + encoded.size())
        return Result<std::vector<uint8_t>>::Err(ErrorCode::EInvalidRequest);
    bytes.resize(length);
    if (EncodeBase64(bytes) != encoded)
        return Result<std::vector<uint8_t>>::Err(ErrorCode::EInvalidRequest);
    return Result<std::vector<uint8_t>>::Ok(std::move(bytes));
}
std::string EncodeBase64(const std::vector<uint8_t>& bytes) {
    std::string output(sodium_base64_ENCODED_LEN(bytes.size(), sodium_base64_VARIANT_ORIGINAL),
                       '\0');
    sodium_bin2base64(output.data(), output.size(), bytes.data(), bytes.size(),
                      sodium_base64_VARIANT_ORIGINAL);
    output.resize(output.size() - 1);
    return output;
}
Result<std::string> P256KeyId(const std::vector<uint8_t>& der) {
    if (!ParseKey(der))
        return Result<std::string>::Err(ErrorCode::EInvalidRequest);
    std::array<uint8_t, SHA256_DIGEST_LENGTH> hash{};
    SHA256(der.data(), der.size(), hash.data());
    constexpr char hex[] = "0123456789abcdef";
    std::string id;
    for (auto byte : hash) {
        id += hex[byte >> 4];
        id += hex[byte & 15];
    }
    return Result<std::string>::Ok(std::move(id));
}
Status VerifyP256(const std::vector<uint8_t>& der, std::string_view message,
                  const std::vector<uint8_t>& signature) {
    auto key = ParseKey(der);
    if (!key || !StrictSignature(signature))
        return Status(ErrorCode::EUnauthorized);
    std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)> ctx(EVP_MD_CTX_new(), EVP_MD_CTX_free);
    if (!ctx)
        return Status(ErrorCode::EInternal);
    if (EVP_DigestVerifyInit(ctx.get(), nullptr, EVP_sha256(), nullptr, key.get()) != 1 ||
        EVP_DigestVerify(ctx.get(), signature.data(), signature.size(),
                         reinterpret_cast<const uint8_t*>(message.data()), message.size()) != 1)
        return Status(ErrorCode::EUnauthorized);
    return Status::Ok();
}
Status VerifyCommand(const Command& c, std::string_view sig,
                     const std::map<std::string, std::vector<uint8_t>>& keys) {
    auto canonical = CanonicalizeCommand(c);
    if (!canonical)
        return Status(canonical.code());
    const auto key = keys.find(c.key_id);
    if (key == keys.end())
        return Status(ErrorCode::EUnauthorized);
    auto id = P256KeyId(key->second);
    auto decoded = DecodeBase64(sig);
    if (!id || id.value() != c.key_id || !decoded)
        return Status(ErrorCode::EUnauthorized);
    return VerifyP256(key->second, canonical.value(), decoded.value());
}
Result<std::vector<uint8_t>>
AuthenticationInput(std::string_view id, const std::vector<uint8_t>& nonce, std::string_view ts) {
    if (id.empty() || id.find('\0') != std::string_view::npos || !Utf16(id) || nonce.size() != 32 ||
        !IsValidTimestamp(ts))
        return Result<std::vector<uint8_t>>::Err(ErrorCode::EInvalidRequest);
    std::vector<uint8_t> input;
    for (auto part : {std::string_view("km3-auth-v1"), id}) {
        input.insert(input.end(), part.begin(), part.end());
        input.push_back(0);
    }
    input.insert(input.end(), nonce.begin(), nonce.end());
    input.push_back(0);
    input.insert(input.end(), ts.begin(), ts.end());
    return Result<std::vector<uint8_t>>::Ok(std::move(input));
}
Result<std::vector<uint8_t>> SignEd25519(const std::vector<uint8_t>& key,
                                         const std::vector<uint8_t>& message) {
    if (sodium_init() < 0 || key.size() != crypto_sign_SECRETKEYBYTES)
        return Result<std::vector<uint8_t>>::Err(ErrorCode::EInvalidRequest);
    std::vector<uint8_t> signature(crypto_sign_BYTES);
    if (crypto_sign_detached(signature.data(), nullptr, message.data(), message.size(),
                             key.data()) != 0)
        return Result<std::vector<uint8_t>>::Err(ErrorCode::EInternal);
    return Result<std::vector<uint8_t>>::Ok(std::move(signature));
}
Status VerifyEd25519(const std::vector<uint8_t>& key, const std::vector<uint8_t>& message,
                     const std::vector<uint8_t>& signature) {
    if (sodium_init() < 0 || key.size() != crypto_sign_PUBLICKEYBYTES ||
        signature.size() != crypto_sign_BYTES ||
        crypto_sign_verify_detached(signature.data(), message.data(), message.size(), key.data()) !=
            0)
        return Status(ErrorCode::EUnauthorized);
    return Status::Ok();
}
}  // namespace km3::security
