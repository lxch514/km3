#pragma once
#include "km3/core/command_processor.hpp"
namespace km3::core {
Result<protocol::Message> EncodeCommandMessage(const protocol::SignedCommand& command,
                                               const Clock& clock);
Result<std::string> EncodeCloudMessage(const protocol::Message& message, const Clock& clock);
}  // namespace km3::core
