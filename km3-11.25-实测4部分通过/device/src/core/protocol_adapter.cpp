#include "km3/core/protocol_adapter.hpp"
#include "km3/clock.hpp"
#include <google/protobuf/util/json_util.h>
#include <nlohmann/json.hpp>

namespace km3::core {
const char* CommandName(protocol::CommandType type) {
    switch (type) {
    case protocol::CMD_CLIMB:
        return "climb.set_velocity";
    case protocol::CMD_STOP:
        return "motion.stop";
    case protocol::CMD_SET_POSITION:
        return "suspension.set_position";
    case protocol::CMD_SET_THRUSTER:
        return "thruster.set_output";
    case protocol::CMD_SET_LIFT:
        return "lift.set_position";
    case protocol::CMD_SET_RELAY:
        return "relay.set_channel";
    case protocol::CMD_SET_BRUSH:
        return "brush.set_enabled";
    case protocol::CMD_SET_SUCTION:
        return "suction.set_enabled";
    case protocol::CMD_SET_AIR_KNIFE:
        return "airknife.set_enabled";
    case protocol::CMD_ESTOP:
        return "estop";
    case protocol::CMD_ESTOP_CLEAR:
        return "estop.clear";
    case protocol::CMD_CONFIG_UPDATE:
        return "config.update";
    case protocol::CMD_REBOOT:
        return "device.reboot";
    default:
        return "";
    }
}
protocol::Message NewMessage(protocol::MessageType type, const Clock& clock) {
    protocol::Message message;
    message.set_type(type);
    message.set_id(NewUuidV4());
    message.set_ts_us(clock.WallUs());
    return message;
}
Result<protocol::SignedCommand> DecodeCommandMessage(const protocol::Message& message,
                                                     uint16_t frame_type) {
    const protocol::Command* command = nullptr;
    if (frame_type == protocol::COMMAND && message.type() == protocol::COMMAND &&
        message.has_command() && message.command().type() != protocol::CMD_ESTOP)
        command = &message.command();
    if (frame_type == protocol::ESTOP && message.type() == protocol::ESTOP && message.has_estop() &&
        message.estop().has_command() && message.estop().command().type() == protocol::CMD_ESTOP)
        command = &message.estop().command();
    if (!command || message.ts_us() == 0 || command->command_seq() == 0 ||
        CommandName(command->type())[0] == '\0' ||
        command->sig_alg() != security::kSignatureAlgorithm ||
        (message.type() == protocol::COMMAND && command->priority() < 2))
        return Result<protocol::SignedCommand>::Err(ErrorCode::EInvalidRequest);
    protocol::SignedCommand result;
    auto& c = result.command;
    c.device_id = command->device_id();
    c.command_id = command->command_id();
    c.command_type = CommandName(command->type());
    for (const auto& [key, value] : command->params()) c.params.emplace(key, value);
    c.priority = command->priority();
    c.timeout_ms = command->timeout_ms();
    c.ts = command->ts();
    c.command_seq = std::to_string(command->command_seq());
    c.key_id = command->key_id();
    result.sig_alg = command->sig_alg();
    result.sig = command->signature();
    result.estop = message.type() == protocol::ESTOP;
    result.message_id = message.id();
    result.message_ts = FormatRfc3339(message.ts_us());
    // Reuse strict outer metadata/schema/algorithm checks; never sign protobuf's JSON form.
    auto encoded = protocol::EncodeCommandEnvelope(result);
    if (!encoded)
        return Result<protocol::SignedCommand>::Err(encoded.code());
    return Result<protocol::SignedCommand>::Ok(std::move(result));
}
Result<protocol::Message> EncodeCommandMessage(const protocol::SignedCommand& input,
                                               const Clock& clock) {
    auto validated = protocol::EncodeCommandEnvelope(input);
    if (!validated)
        return Result<protocol::Message>::Err(validated.code());
    protocol::CommandType type = protocol::CMD_UNKNOWN;
    for (auto candidate :
         {protocol::CMD_CLIMB, protocol::CMD_STOP, protocol::CMD_SET_POSITION,
          protocol::CMD_SET_THRUSTER, protocol::CMD_SET_LIFT, protocol::CMD_SET_BRUSH,
          protocol::CMD_SET_RELAY,
          protocol::CMD_SET_SUCTION, protocol::CMD_SET_AIR_KNIFE, protocol::CMD_ESTOP,
          protocol::CMD_CONFIG_UPDATE, protocol::CMD_ESTOP_CLEAR, protocol::CMD_REBOOT})
        if (input.command.command_type == CommandName(candidate))
            type = candidate;
    if (type == protocol::CMD_UNKNOWN)
        return Result<protocol::Message>::Err(ErrorCode::EInvalidRequest);
    auto output = NewMessage(input.estop ? protocol::ESTOP : protocol::COMMAND, clock);
    output.set_id(input.message_id);
    const auto outer_time = ParseTimestampUs(input.message_ts);
    if (!outer_time)
        return Result<protocol::Message>::Err(outer_time.code());
    output.set_ts_us(outer_time.value());
    auto* command =
        input.estop ? output.mutable_estop()->mutable_command() : output.mutable_command();
    const auto& c = input.command;
    command->set_device_id(c.device_id);
    command->set_command_id(c.command_id);
    command->set_type(type);
    for (const auto& [key, value] : c.params) (*command->mutable_params())[key] = value;
    command->set_priority(c.priority);
    command->set_timeout_ms(c.timeout_ms);
    command->set_ts(c.ts);
    command->set_command_seq(std::stoull(c.command_seq));
    command->set_key_id(c.key_id);
    command->set_sig_alg(input.sig_alg);
    command->set_signature(input.sig);
    return Result<protocol::Message>::Ok(std::move(output));
}
Result<std::string> EncodeCloudMessage(const protocol::Message& message, const Clock& clock) {
    using Json = nlohmann::json;
    std::string type;
    Json payload;
    switch (message.type()) {
    case protocol::COMMAND_ACK:
        if (!message.has_command_ack())
            return Result<std::string>::Err(ErrorCode::EInvalidRequest);
        type = "ack";
        payload = {{"command_id", message.command_ack().command_id()},
                   {"accepted", message.command_ack().accepted()}};
        if (!message.command_ack().error_code().empty())
            payload["error_code"] = message.command_ack().error_code();
        if (!message.command_ack().message().empty())
            payload["message"] = message.command_ack().message();
        break;
    case protocol::COMMAND_RESULT:
        if (!message.has_command_result())
            return Result<std::string>::Err(ErrorCode::EInvalidRequest);
        type = "result";
        payload = {{"command_id", message.command_result().command_id()},
                   {"success", message.command_result().success()},
                   {"data", Json::object()},
                   {"message", message.command_result().message()}};
        for (const auto& [key, value] : message.command_result().data())
            payload["data"][key] = value;
        if (!message.command_result().error_code().empty())
            payload["error_code"] = message.command_result().error_code();
        break;
    case protocol::STATUS_REPORT: {
        if (!message.has_status())
            return Result<std::string>::Err(ErrorCode::EInvalidRequest);
        type = "status";
        google::protobuf::util::JsonPrintOptions options;
        options.preserve_proto_field_names = true;
        std::string text;
        if (!google::protobuf::util::MessageToJsonString(message.status(), &text, options).ok())
            return Result<std::string>::Err(ErrorCode::EInternal);
        payload = Json::parse(text);
        break;
    }
    case protocol::HEARTBEAT:
        if (!message.has_heartbeat())
            return Result<std::string>::Err(ErrorCode::EInvalidRequest);
        type = "heartbeat";
        payload = {{"sequence", message.heartbeat().sequence()}};
        break;
    case protocol::ERROR:
        if (!message.has_error())
            return Result<std::string>::Err(ErrorCode::EInvalidRequest);
        type = "error";
        payload = {{"error_code", message.error().error_code()},
                   {"message", message.error().message()}};
        break;
    default:
        return Result<std::string>::Err(ErrorCode::EInvalidRequest);
    }
    try {
        return Result<std::string>::Ok(Json{
            {"type", type},
            {"id", message.id().empty() ? NewUuidV4() : message.id()},
            {"ts", FormatRfc3339(message.ts_us() ? message.ts_us() : clock.WallUs())},
            {"payload", payload}}.dump());
    } catch (const Json::exception&) {
        return Result<std::string>::Err(ErrorCode::EInvalidRequest);
    }
}
}  // namespace km3::core
