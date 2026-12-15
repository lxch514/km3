#include "km3/core/command_processor.hpp"
#include <algorithm>
#include <cerrno>
#include <charconv>
#include <cmath>
#include <cstdlib>
#include <limits>
#include <nlohmann/json.hpp>
#include <openssl/sha.h>
#include <regex>
#include <set>

namespace km3::core {
namespace {
using Json = nlohmann::json;
bool Hex64(const std::string& s) {
    return s.size() == 64 && s.find_first_not_of("0123456789abcdef") == std::string::npos;
}
bool Sequence(const std::string& text, uint64_t* value) {
    if (text.empty() || text[0] < '1' || text[0] > '9')
        return false;
    const auto result = std::from_chars(text.data(), text.data() + text.size(), *value);
    return result.ec == std::errc{} && result.ptr == text.data() + text.size();
}
std::string Digest(const std::string& text) {
    unsigned char digest[SHA256_DIGEST_LENGTH]{};
    SHA256(reinterpret_cast<const unsigned char*>(text.data()), text.size(), digest);
    constexpr char hex[] = "0123456789abcdef";
    std::string result;
    for (auto byte : digest) {
        result += hex[byte >> 4U];
        result += hex[byte & 15U];
    }
    return result;
}
std::string BusinessFingerprint(const security::Command& c) {
    auto json = Json::parse(security::CanonicalizeCommand(c).value());
    // A retry with a new seq/time still denotes the same business operation, never a new dispatch.
    json.erase("command_seq");
    json.erase("ts");
    json.erase("key_id");
    return Digest(json.dump());
}
bool TerminalValid(const protocol::CommandResult& r) {
    auto state = r.data().find("execution_state"), basis = r.data().find("completion_basis");
    if (state == r.data().end() || basis == r.data().end() || !IsUuidV7(r.command_id()))
        return false;
    if (state->second == "confirmed")
        return r.success() && (r.error_code().empty() || r.error_code() == "EOK") &&
               (basis->second == "write_ack" || basis->second == "feedback_reached");
    return !r.success() && (state->second == "failed" || state->second == "unknown") &&
           basis->second == "unconfirmed" && !r.error_code().empty() &&
           protocol::ParseErrorName(r.error_code()).ok() && r.error_code() != "EOK";
}
protocol::CommandResult Unknown(const std::string& id, ErrorCode code) {
    protocol::CommandResult result;
    result.set_command_id(id);
    result.set_success(false);
    result.set_error_code(ToString(code));
    result.set_message("执行结果未知，请确认设备状态");
    (*result.mutable_data())["execution_state"] = "unknown";
    (*result.mutable_data())["completion_basis"] = "unconfirmed";
    return result;
}
bool Number(const std::string& text, double* result) {
    static const std::regex decimal("-?(0|[1-9][0-9]*)(\\.[0-9]+)?([eE][+-]?[0-9]+)?");
    if (!std::regex_match(text, decimal))
        return false;
    errno = 0;
    char* end = nullptr;
    *result = std::strtod(text.c_str(), &end);
    return errno != ERANGE && end == text.c_str() + text.size() && std::isfinite(*result);
}
bool ExactKeys(const std::map<std::string, std::string>& p,
               std::initializer_list<const char*> keys) {
    if (p.size() != keys.size())
        return false;
    for (const auto* key : keys)
        if (p.find(key) == p.end())
            return false;
    return true;
}
ErrorCode Parameters(const security::Command& c, const protocol::StatusReport& status,
                     uint64_t last_status_mono, uint64_t now) {
    if (c.command_type == "estop")
        return c.params.empty() && c.priority == 1 ? ErrorCode::Ok : ErrorCode::EInvalidRequest;
    if (c.command_type == "motion.stop") {
        const auto target = c.params.find("target_id");
        return ExactKeys(c.params, {"target_id"}) && target != c.params.end() &&
                       !target->second.empty() && target->second.size() <= 128 &&
                       c.priority >= 2 && c.priority <= 5
                   ? ErrorCode::Ok : ErrorCode::EInvalidRequest;
    }
    if (c.priority < 2 || c.priority > 5)
        return ErrorCode::EInvalidRequest;
    if (c.command_type == "estop.clear") {
        if (!c.params.empty()) return ErrorCode::EInvalidRequest;
        if (!status.estop_state_known() || !status.estop_latched() ||
            !status.estop_clear_supported() || status.mode() != "estop")
            return ErrorCode::ECommandRejected;
        if (!last_status_mono || !status.max_age_ms() || now < last_status_mono ||
            now - last_status_mono > static_cast<uint64_t>(status.max_age_ms()) * 1000U ||
            now < status.sample_mono_us() ||
            now - status.sample_mono_us() > static_cast<uint64_t>(status.max_age_ms()) * 1000U)
            return ErrorCode::EDeviceOffline;
        return ErrorCode::Ok;
    }
    if (c.command_type == "lift.set_position" && c.params.count("position_steps"))
        return ErrorCode::EInvalidRequest;
    // Administrative operations have no implementation/capability in this milestone.
    if (c.command_type == "config.update" || c.command_type == "device.reboot")
        return ErrorCode::ECommandRejected;
    auto target = c.params.find("target_id");
    if (target == c.params.end() || target->second.empty())
        return ErrorCode::EInvalidRequest;
    const protocol::TargetCapability* capability = nullptr;
    for (const auto& candidate : status.capabilities().targets())
        if (candidate.target_id() == target->second) {
            capability = &candidate;
            break;
        }
    if (!capability || !capability->available())
        return ErrorCode::ECommandRejected;
    if (!last_status_mono || !status.max_age_ms() || now < last_status_mono ||
        now - last_status_mono > static_cast<uint64_t>(status.max_age_ms()) * 1000U ||
        now < status.sample_mono_us() ||
        now - status.sample_mono_us() > static_cast<uint64_t>(status.max_age_ms()) * 1000U)
        return ErrorCode::EDeviceOffline;
    protocol::CommandType command_type = protocol::CMD_UNKNOWN;
    for (auto supported : capability->supported_commands())
        if (c.command_type == CommandName(static_cast<protocol::CommandType>(supported)))
            command_type = static_cast<protocol::CommandType>(supported);
    if (command_type == protocol::CMD_UNKNOWN)
        return ErrorCode::ECommandRejected;
    const char* numeric = nullptr;
    switch (command_type) {
    case protocol::CMD_CLIMB:
        if (!ExactKeys(c.params, {"target_id", "speed_mps", "direction"}) ||
            (c.params.at("direction") != "up" && c.params.at("direction") != "down"))
            return ErrorCode::EInvalidRequest;
        numeric = "speed_mps";
        break;
    case protocol::CMD_STOP:
        return ExactKeys(c.params, {"target_id"}) ? ErrorCode::Ok : ErrorCode::EInvalidRequest;
    case protocol::CMD_SET_THRUSTER:
        if (!ExactKeys(c.params, {"target_id", "output_percent"}))
            return ErrorCode::EInvalidRequest;
        numeric = "output_percent";
        break;
    case protocol::CMD_SET_LIFT: {
        // 速度可选：带了就多一个键，没带仍是三键。
        const bool has_speed = c.params.count("speed") != 0;
        if ((has_speed ? !ExactKeys(c.params, {"target_id", "position", "unit", "speed"})
                       : !ExactKeys(c.params, {"target_id", "position", "unit"})) ||
            (c.params.at("unit") != "mm" && c.params.at("unit") != "deg"))
            return ErrorCode::EInvalidRequest;
        if (std::find(capability->position_units().begin(), capability->position_units().end(),
                      c.params.at("unit")) == capability->position_units().end())
            return ErrorCode::ECommandRejected;
        // 速度只对毫米轴开放，且必须是正的有限值；上限由驱动按电机参数核定。
        if (has_speed) {
            double speed = 0;
            if (c.params.at("unit") != "mm" || !Number(c.params.at("speed"), &speed) || speed <= 0)
                return ErrorCode::EInvalidRequest;
        }
        numeric = "position";
        break;
    }
    case protocol::CMD_SET_LIFT_ENABLE:
        // 使能/失能只带目标与布尔，没有数值参数可校验。
        if (!ExactKeys(c.params, {"target_id", "enabled"}))
            return ErrorCode::EInvalidRequest;
        return c.params.at("enabled") == "true" || c.params.at("enabled") == "false"
                   ? ErrorCode::Ok
                   : ErrorCode::EInvalidRequest;
    case protocol::CMD_SET_POSITION:
        if (!ExactKeys(c.params, {"target_id", "position_steps"}))
            return ErrorCode::EInvalidRequest;
        numeric = "position_steps";
        break;
    case protocol::CMD_SET_RELAY: {
        if (!ExactKeys(c.params, {"target_id", "channel", "enabled"}))
            return ErrorCode::EInvalidRequest;
        unsigned channel = 0;
        const auto& text = c.params.at("channel");
        const auto parsed = std::from_chars(text.data(), text.data() + text.size(), channel);
        if (text.empty() || parsed.ec != std::errc{} || parsed.ptr != text.data() + text.size() ||
            channel < 1 || channel > 255)
            return ErrorCode::EInvalidRequest;
        if (std::find(capability->channels().begin(), capability->channels().end(), channel) ==
            capability->channels().end())
            return ErrorCode::ECommandRejected;
        return c.params.at("enabled") == "true" || c.params.at("enabled") == "false"
                   ? ErrorCode::Ok : ErrorCode::EInvalidRequest;
    }
    case protocol::CMD_SET_BRUSH:
        // Deprecated compatibility name is authorized only by the configured relay channel.
        if (capability->deprecated_brush_channel_presence_case() != protocol::TargetCapability::kDeprecatedBrushChannel ||
            std::find(capability->channels().begin(), capability->channels().end(),
                      capability->deprecated_brush_channel()) == capability->channels().end())
            return ErrorCode::ECommandRejected;
        [[fallthrough]];
    case protocol::CMD_SET_SUCTION:
    case protocol::CMD_SET_AIR_KNIFE:
        if (!ExactKeys(c.params, {"target_id", "enabled"}))
            return ErrorCode::EInvalidRequest;
        return c.params.at("enabled") == "true" || c.params.at("enabled") == "false"
                   ? ErrorCode::Ok
                   : ErrorCode::EInvalidRequest;
    default:
        return ErrorCode::ECommandRejected;
    }
    double value = 0;
    if (!Number(c.params.at(numeric), &value))
        return ErrorCode::EInvalidRequest;
    if (command_type == protocol::CMD_SET_POSITION) {
        if (value < INT32_MIN || value > INT32_MAX || std::floor(value) != value ||
            c.params.at(numeric).find_first_of(".eE") != std::string::npos)
            return ErrorCode::EInvalidRequest;
    } else if (command_type != protocol::CMD_SET_LIFT &&
               (value < 0 || (command_type == protocol::CMD_SET_THRUSTER && value > 100)))
        return ErrorCode::EInvalidRequest;
    // A declared operation without an explicit configured numeric range cannot authorize motion.
    for (const auto& range : capability->ranges()) {
        if (range.parameter() != numeric ||
            (command_type == protocol::CMD_SET_LIFT && range.unit() != c.params.at("unit")))
            continue;
        double minimum = 0, maximum = 0;
        if (!Number(range.min_value(), &minimum) || !Number(range.max_value(), &maximum) ||
            minimum > maximum || value < minimum || value > maximum)
            return ErrorCode::EInvalidRequest;
        return ErrorCode::Ok;
    }
    return ErrorCode::ECommandRejected;
}
bool IsMotion(const std::string& type) {
    return type != "estop" && type != "config.update" && type != "device.reboot";
}
}  // namespace

Status ValidateStopCommand(const std::string& device_id, const TrustedKeys& keys,
                           const protocol::SignedCommand& command) {
    const auto& c=command.command;
    if ((c.command_type!="estop" && c.command_type!="motion.stop") ||
        !security::CanonicalizeCommand(c) || !IsUuidV7(c.command_id) || c.device_id!=device_id ||
        command.sig_alg!=security::kSignatureAlgorithm || command.estop!=(c.command_type=="estop"))
        return Status(ErrorCode::EInvalidRequest);
    const auto verified=security::VerifyCommand(c,command.sig,keys);
    if(!verified)return Status(verified.code());
    return Status(Parameters(c,{},0,0));
}
bool ValidateStatusMetadata(const std::string& device_id, const protocol::StatusReport& report,
                            uint64_t now) {
    static const std::regex boot("[0-9a-f]{8}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{12}");
    if (report.device_id() != device_id || !std::regex_match(report.boot_id(), boot) ||
        !report.sample_seq() || !report.sample_mono_us() ||
        report.received_mono_us() < report.sample_mono_us() || report.received_mono_us() > now ||
        report.clock_domain() != "device_monotonic")
        return false;
    std::set<std::string> targets;
    for (const auto& target : report.capabilities().targets())
        if (!targets.insert(target.target_id()).second)
            return false;
    return true;
}
Status ValidateOrdinaryDispatch(const security::Command& command,
                                const protocol::StatusReport& status, uint64_t received,
                                const Clock& clock, const std::string& expected_boot,
                                uint32_t timeout_max_ms, uint32_t future_skew_ms) {
    if (command.command_type == "estop" || command.command_type == "motion.stop")
        return Status(ErrorCode::EInvalidRequest);
    if (expected_boot.empty() || status.boot_id() != expected_boot || (status.mode() == "estop" && command.command_type != "estop.clear") ||
        status.mode() == "stop_unknown")
        return Status(ErrorCode::ECommandRejected);
    if (clock.WallUs() / 1000U > static_cast<uint64_t>(INT64_MAX))
        return Status(ErrorCode::EInvalidRequest);
    const auto bounds = security::ValidateOrdinaryCommandTimeBounds(
        command, static_cast<int64_t>(clock.WallUs() / 1000U), timeout_max_ms, future_skew_ms);
    if (!bounds.ok()) return bounds;
    const auto stamp = ParseTimestampUs(command.ts);
    const auto timeout = static_cast<uint64_t>(command.timeout_ms) * 1000U;
    if (!stamp || stamp.value() > UINT64_MAX - timeout)
        return Status(ErrorCode::EInvalidRequest);
    if (clock.WallUs() >= stamp.value() + timeout)
        return Status(ErrorCode::ECommandTimeout);
    if (IsMotion(command.command_type) && !clock.Synchronized())
        return Status(ErrorCode::ECommandRejected);
    if (!ValidateStatusMetadata(command.device_id, status, clock.MonoUs()))
        return Status(ErrorCode::EDeviceOffline);
    return Status(Parameters(command, status, received, clock.MonoUs()));
}
struct CommandProcessor::Impl {
    std::string device_id;
    TrustedKeys keys;
    Clock& clock;
    StateStore& store;
    Json journal;
    size_t max_pending, max_records, max_bytes;
    uint64_t expiry_skew_us;
    uint32_t timeout_max_ms, future_skew_ms;
    bool healthy = false;
    bool direct = false;
    protocol::StatusReport status;
    uint64_t status_received = 0;
    std::map<std::string, uint64_t> deadlines;
    std::set<std::string> retired_boots;
    Impl(std::string id, TrustedKeys trusted, Clock& time, StateStore& storage, size_t capacity, size_t records, size_t bytes, uint64_t skew, uint32_t timeout, uint32_t future)
        : device_id(std::move(id)), keys(std::move(trusted)), clock(time), store(storage),
          max_pending(capacity), max_records(records), max_bytes(bytes), expiry_skew_us(skew * 1000U),
          timeout_max_ms(timeout), future_skew_ms(future) {
        journal = Json{{"version", 2}, {"keys", Json::object()}, {"commands", Json::object()}};
    }
    void Prune(Json& candidate) {
        const auto wall = clock.WallUs();
        auto& records = candidate["commands"];
        for (auto it = records.begin(); it != records.end();) {
            const auto expiry = it.value().value("expires_us", uint64_t{0});
            if (it.value()["phase"] == "terminal" && expiry && wall >= expiry)
                it = records.erase(it);
            else ++it;
        }
    }
    bool Persist(Json candidate) {
        Prune(candidate);
        const auto text = candidate.dump();
        if (candidate["commands"].size() > max_records || text.size() > max_bytes ||
            !store.Save(text).ok()) {
            healthy = false;
            return false;
        }
        journal = std::move(candidate);
        return true;
    }
    protocol::Message ResultMessage(const protocol::CommandResult& result) {
        auto message = NewMessage(protocol::COMMAND_RESULT, clock);
        *message.mutable_command_result() = result;
        return message;
    }
};
CommandProcessor::CommandProcessor(std::string id, TrustedKeys keys, Clock& clock,
                                   StateStore& store, size_t max_pending, size_t max_records,
                                   size_t max_bytes, uint64_t expiry_skew_ms,
                                   uint32_t timeout_max_ms, uint32_t future_skew_ms)
    : impl_(std::make_unique<Impl>(std::move(id), std::move(keys), clock, store, max_pending,
                                  max_records, max_bytes, expiry_skew_ms, timeout_max_ms, future_skew_ms)) {}
CommandProcessor::~CommandProcessor() = default;
Status CommandProcessor::Open() {
    auto& s = *impl_;
    s.healthy = false;
    const auto text = s.store.Load();
    if (!text || text.value().size() > s.max_bytes || !protocol::IsStrictJson(text.value()))
        return Status(ErrorCode::EInvalidConfig);
    try {
        auto journal = Json::parse(text.value());
        if (!journal.is_object() || journal.size() != 3 || (journal.at("version") != 1 && journal.at("version") != 2) ||
            !journal.at("keys").is_object() || !journal.at("commands").is_object())
            return Status(ErrorCode::EInvalidConfig);
        for (auto it = journal["keys"].begin(); it != journal["keys"].end(); ++it) {
            if (!Hex64(it.key()) || !it.value().is_object() || it.value().size() != 2 ||
                !it.value().at("high_seq").is_string() || !it.value().at("recent").is_array() ||
                it.value().at("recent").empty() || it.value().at("recent").size() > 256)
                return Status(ErrorCode::EInvalidConfig);
            uint64_t high = 0, prior = 0;
            if (!Sequence(it.value()["high_seq"].get<std::string>(), &high))
                return Status(ErrorCode::EInvalidConfig);
            for (const auto& seq : it.value()["recent"]) {
                uint64_t current = 0;
                if (!seq.is_string() || !Sequence(seq.get<std::string>(), &current) ||
                    current <= prior || current > high)
                    return Status(ErrorCode::EInvalidConfig);
                prior = current;
            }
            if (prior != high)
                return Status(ErrorCode::EInvalidConfig);
        }
        const bool legacy = journal["version"] == 1;
        if (journal["commands"].size() > s.max_records || text.value().size() > s.max_bytes)
            return Status(ErrorCode::EInvalidConfig);
        bool recovered = legacy;
        for (auto it = journal["commands"].begin(); it != journal["commands"].end(); ++it) {
            auto& record = it.value();
            if (!IsUuidV7(it.key()) || !record.is_object() || record.size() != (legacy ? 4U : 5U) ||
                !record.at("fingerprint").is_string() ||
                !Hex64(record["fingerprint"].get<std::string>()) ||
                !record.at("phase").is_string() || !record.at("result").is_string() ||
                !record.at("target_id").is_string())
                return Status(ErrorCode::EInvalidConfig);
            if (!legacy && (!record.at("expires_us").is_number_unsigned()))
                return Status(ErrorCode::EInvalidConfig);
            if (legacy) record["expires_us"] = uint64_t{0}; // Unknown expiry is never guessed.
            if (record["phase"] == "pending" && record["result"] == "") {
                auto result = Unknown(it.key(), ErrorCode::EInternal);
                if (record["target_id"] != "")
                    (*result.mutable_data())["target_id"] = record["target_id"].get<std::string>();
                const auto serialized = result.SerializeAsString();
                record["phase"] = "terminal";
                record["result"] = security::EncodeBase64(
                    std::vector<uint8_t>(serialized.begin(), serialized.end()));
                recovered = true;
            } else if (record["phase"] == "terminal") {
                auto bytes = security::DecodeBase64(record["result"].get<std::string>());
                protocol::CommandResult result;
                if (!bytes ||
                    !result.ParseFromArray(bytes.value().data(),
                                           static_cast<int>(bytes.value().size())) ||
                    result.command_id() != it.key() || !TerminalValid(result))
                    return Status(ErrorCode::EInvalidConfig);
            } else
                return Status(ErrorCode::EInvalidConfig);
        }
        journal["version"] = 2;
        s.journal = std::move(journal);
        s.healthy = true;
        s.deadlines.clear();
        if (recovered && !s.Persist(s.journal))
            return Status(ErrorCode::EInternal);
        return Status::Ok();
    } catch (const Json::exception&) {
        return Status(ErrorCode::EInvalidConfig);
    }
}
void CommandProcessor::SetDirectOnline(bool online) {
    impl_->direct = online;
}
bool CommandProcessor::SetStatus(const protocol::StatusReport& report) {
    auto& s = *impl_;
    const auto now=s.clock.MonoUs();
    if(!ValidateStatusMetadata(s.device_id,report,now) || s.retired_boots.count(report.boot_id()))return false;
    if (!s.status.boot_id().empty()) {
        if (report.boot_id() == s.status.boot_id()) {
            if (report.sample_seq() <= s.status.sample_seq() ||
                report.sample_mono_us() < s.status.sample_mono_us())
                return false;
        }
    }
    if (!s.status.boot_id().empty() && report.boot_id() != s.status.boot_id())
        s.retired_boots.insert(s.status.boot_id());
    s.status = report;
    s.status_received = now;
    return true;
}
bool CommandProcessor::Healthy() const {
    return impl_->healthy;
}
Admission CommandProcessor::Admit(const protocol::SignedCommand& signed_command, Channel channel) {
    auto& s = *impl_;
    const auto& c = signed_command.command;
    Admission out;
    out.ack = NewMessage(protocol::COMMAND_ACK, s.clock);
    out.ack.mutable_command_ack()->set_command_id(c.command_id);
    auto reject = [&](ErrorCode code) {
        out.ack.mutable_command_ack()->set_accepted(false);
        out.ack.mutable_command_ack()->set_error_code(ToString(code));
        if (c.command_type == "lift.set_position" && c.params.count("position_steps"))
            out.ack.mutable_command_ack()->set_message("改用 position + unit");
        return out;
    };
    const bool clear = c.command_type == "estop.clear";
    if (clear && channel != Channel::Direct) return reject(ErrorCode::ECommandRejected);
    const bool stop = c.command_type == "estop" || c.command_type == "motion.stop";
    auto canonical = security::CanonicalizeCommand(c);
    if (!canonical || !IsUuidV7(c.command_id) || c.device_id != s.device_id ||
        signed_command.sig_alg != security::kSignatureAlgorithm ||
        (signed_command.estop != (c.command_type == "estop")))
        return reject(ErrorCode::EInvalidRequest);
    const auto verified = security::VerifyCommand(c, signed_command.sig, s.keys);
    if (!verified)
        return reject(verified.code());
    if (stop) {
        const auto error = Parameters(c, s.status, s.status_received, s.clock.MonoUs());
        if (error != ErrorCode::Ok) return reject(error);
        out.ack.mutable_command_ack()->set_accepted(true);
        out.dispatch = true;
        out.estop = signed_command.estop;
        out.deadline_mono_us = s.clock.MonoUs() + 500000;
        return out; // No persistence, capacity, authority, clock or health dependency.
    }
    if (clear && !s.keys.HasCapability(c.key_id, "estop.clear"))
        return reject(ErrorCode::EUnauthorized);
    if (!s.healthy) return reject(ErrorCode::EInternal);
    if ((s.status.mode() == "estop" && !clear) || s.status.mode() == "stop_unknown") {
        out.latch_rejection = true;
        return reject(ErrorCode::ECommandRejected);
    }
    if (s.clock.WallUs() / 1000U > static_cast<uint64_t>(INT64_MAX))
        return reject(ErrorCode::EInvalidRequest);
    const auto bounds = security::ValidateOrdinaryCommandTimeBounds(
        c, static_cast<int64_t>(s.clock.WallUs() / 1000U), s.timeout_max_ms, s.future_skew_ms);
    if (!bounds.ok()) return reject(bounds.code());
    const auto timestamp = ParseTimestampUs(c.ts);
    const auto timeout_us = static_cast<uint64_t>(c.timeout_ms) * 1000U;
    if (!timestamp || timestamp.value() > UINT64_MAX - timeout_us)
        return reject(ErrorCode::EInvalidRequest);
    const auto wall = s.clock.WallUs(), mono = s.clock.MonoUs();
    const auto expiry = timestamp.value() + timeout_us;
    if (wall >= expiry || expiry - wall > UINT64_MAX - mono)
        return reject(ErrorCode::ECommandTimeout);
    if (IsMotion(c.command_type) && !s.clock.Synchronized())
        return reject(ErrorCode::ECommandRejected);
    uint64_t seq = 0;
    if (!Sequence(c.command_seq, &seq))
        return reject(ErrorCode::EInvalidRequest);
    auto key_state = s.journal["keys"].find(c.key_id);
    if (key_state != s.journal["keys"].end()) {
        uint64_t previous = 0;
        if (!Sequence(key_state->at("high_seq").get<std::string>(), &previous) || seq <= previous)
            return reject(ErrorCode::ECommandRejected);
    }
    s.Prune(s.journal);
    const auto fingerprint = BusinessFingerprint(c);
    const auto old = s.journal["commands"].find(c.command_id);
    const bool duplicate = old != s.journal["commands"].end();
    if (duplicate && old->at("fingerprint") != fingerprint)
        return reject(ErrorCode::ECommandRejected);
    // Previously admitted commands recover their result even after capability/authority changes;
    // this never re-dispatches. A new command must pass all current admission gates.
    if (!duplicate) {
        if (channel == Channel::Relay && s.direct && IsMotion(c.command_type))
            return reject(ErrorCode::EBusyLocalAuthority);
        if (!signed_command.estop) {
            const size_t pending = s.deadlines.size();
            if (pending >= s.max_pending)
                return reject(ErrorCode::EDeviceBusy);
        }
        const auto parameter_error = Parameters(c, s.status, s.status_received, mono);
        if (parameter_error != ErrorCode::Ok)
            return reject(parameter_error);
    }
    auto candidate = s.journal;
    s.Prune(candidate);
    if (!duplicate && candidate["commands"].size() >= s.max_records)
        return reject(ErrorCode::EDeviceBusy);
    auto& key = candidate["keys"][c.key_id];
    if (key.is_null())
        key = Json{{"high_seq", c.command_seq}, {"recent", Json::array()}};
    key["high_seq"] = c.command_seq;
    key["recent"].push_back(c.command_seq);
    if (key["recent"].size() > 256)
        key["recent"].erase(key["recent"].begin());
    if (!duplicate)
        candidate["commands"][c.command_id] =
            Json{{"fingerprint", fingerprint},
                 {"phase", "pending"},
                 {"result", ""},
                 {"target_id", c.params.count("target_id") ? c.params.at("target_id") : ""},
                 {"expires_us", expiry > UINT64_MAX - s.expiry_skew_us ? UINT64_MAX
                                                                     : expiry + s.expiry_skew_us}};
    if (candidate.dump().size() > s.max_bytes) return reject(ErrorCode::EDeviceBusy);
    if (!s.Persist(std::move(candidate)))
        return reject(ErrorCode::EInternal);
    out.ack.mutable_command_ack()->set_accepted(true);
    if (duplicate) {
        const auto& record = s.journal["commands"][c.command_id];
        if (record["phase"] == "terminal") {
            auto bytes = security::DecodeBase64(record["result"].get<std::string>());
            protocol::CommandResult result;
            result.ParseFromArray(bytes.value().data(), static_cast<int>(bytes.value().size()));
            out.has_saved_result = true;
            out.saved_result = s.ResultMessage(result);
        }
        return out;
    }
    out.dispatch = true;
    out.estop = signed_command.estop;
    out.deadline_mono_us = mono + std::min(expiry - wall, timeout_us);
    s.deadlines[c.command_id] = out.deadline_mono_us;
    return out;
}
void CommandProcessor::NoteStopDispatched(const protocol::SignedCommand& command) {
    auto& s = *impl_;
    if (!s.healthy) return;
    uint64_t seq = 0, previous = 0;
    if (!Sequence(command.command.command_seq, &seq)) return;
    auto candidate = s.journal;
    auto& key = candidate["keys"][command.command.key_id];
    if (!key.is_null()) Sequence(key["high_seq"].get<std::string>(), &previous);
    if (seq <= previous) return;
    if (key.is_null()) key = Json{{"recent", Json::array()}};
    key["high_seq"] = command.command.command_seq;
    key["recent"].push_back(command.command.command_seq);
    if (key["recent"].size() > 256) key["recent"].erase(key["recent"].begin());
    (void)s.Persist(std::move(candidate));
}
Result<protocol::Message> CommandProcessor::Complete(const protocol::CommandResult& input) {
    auto& s = *impl_;
    if (!s.healthy)
        return Result<protocol::Message>::Err(ErrorCode::EInternal);
    const auto old = s.journal["commands"].find(input.command_id());
    if (old == s.journal["commands"].end())
        return Result<protocol::Message>::Err(ErrorCode::ENotFound);
    if (old->at("phase") == "terminal") {
        auto bytes = security::DecodeBase64(old->at("result").get<std::string>());
        protocol::CommandResult result;
        result.ParseFromArray(bytes.value().data(), static_cast<int>(bytes.value().size()));
        return Result<protocol::Message>::Ok(s.ResultMessage(result));
    }
    const auto expected_target = old->at("target_id").get<std::string>();
    const auto supplied_target = input.data().find("target_id");
    const bool target_matches =
        expected_target.empty()
            ? (supplied_target == input.data().end() || supplied_target->second.empty())
            : (supplied_target != input.data().end() && supplied_target->second == expected_target);
    auto result = TerminalValid(input) && target_matches
                      ? input
                      : Unknown(input.command_id(), ErrorCode::EInternal);
    if (!expected_target.empty())
        (*result.mutable_data())["target_id"] = expected_target;
    auto candidate = s.journal;
    const auto serialized = result.SerializeAsString();
    candidate["commands"][input.command_id()]["phase"] = "terminal";
    candidate["commands"][input.command_id()]["result"] =
        security::EncodeBase64(std::vector<uint8_t>(serialized.begin(), serialized.end()));
    if (!s.Persist(std::move(candidate))) {
        // The durable record is still pending. Keep that recovery evidence and publish only
        // Unknown; never expose a confirmation that could not be durably committed.
        auto ambiguous = Unknown(input.command_id(), ErrorCode::EInternal);
        if (!expected_target.empty())
            (*ambiguous.mutable_data())["target_id"] = expected_target;
        (*ambiguous.mutable_data())["persistence_error"] = "EINTERNAL";
        return Result<protocol::Message>::Ok(s.ResultMessage(ambiguous));
    }
    s.deadlines.erase(input.command_id());
    return Result<protocol::Message>::Ok(s.ResultMessage(result));
}
Result<protocol::Message> CommandProcessor::MarkUnknown(const std::string& id, ErrorCode code) {
    auto result = Unknown(id, code == ErrorCode::Ok ? ErrorCode::EInternal : code);
    const auto record = impl_->journal["commands"].find(id);
    if (record != impl_->journal["commands"].end()) {
        const auto target = record->at("target_id").get<std::string>();
        if (!target.empty())
            (*result.mutable_data())["target_id"] = target;
    }
    return Complete(result);
}
std::vector<protocol::Message> CommandProcessor::ExpirePending() {
    std::vector<std::string> expired;
    for (const auto& [id, deadline] : impl_->deadlines)
        if (impl_->clock.MonoUs() >= deadline)
            expired.push_back(id);
    std::vector<protocol::Message> output;
    for (const auto& id : expired) {
        auto result = MarkUnknown(id, ErrorCode::ECommandTimeout);
        if (result)
            output.push_back(result.value());
    }
    return output;
}
}  // namespace km3::core
