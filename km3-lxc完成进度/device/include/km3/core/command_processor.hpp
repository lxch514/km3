#pragma once
// Non-RT, single owner thread. No hardware ownership and no network key enrollment.
#include "km3.pb.h"
#include "km3/json_protocol.hpp"
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace km3::core {
enum class Channel { Direct, Relay, Tunnel };
class Clock {
public:
    virtual ~Clock() = default;
    virtual uint64_t WallUs() const = 0;
    virtual uint64_t MonoUs() const = 0;
    virtual bool Synchronized() const = 0;
};
class SystemClock final : public Clock {
public:
    uint64_t WallUs() const override;
    uint64_t MonoUs() const override;
    bool Synchronized() const override;
};
// Injected persistence makes write/fsync failures independently testable. A failed write poisons
// admission for the lifetime of the processor; it must never reset and continue in memory.
class StateStore {
public:
    virtual ~StateStore() = default;
    virtual Result<std::string> Load() = 0;
    virtual Status Save(const std::string& state) = 0;
};
class AtomicFileStore final : public StateStore {
public:
    explicit AtomicFileStore(std::string path, size_t max_bytes = 1048576);
    static Status Initialize(const std::string& path);
    Result<std::string> Load() override;
    Status Save(const std::string& state) override;

private:
    std::string path_;
    size_t max_bytes_;
};
struct TrustedKeys : std::map<std::string, std::vector<uint8_t>> {
    using std::map<std::string, std::vector<uint8_t>>::map;
    std::map<std::string, std::vector<std::string>> capabilities;
    bool HasCapability(const std::string& key, const std::string& capability) const;
};
// Pure metadata predicate for deterministic permission-policy tests; actual loader traverses
// descriptors and applies it to every parent and the final file without symlink following.
bool IsRootOwnedTrustEntry(uint32_t owner_uid, uint32_t mode, uint64_t links, bool directory);
Result<TrustedKeys> LoadAuthorizedUsers(const std::string& path);
// Pure strict schema/key parser; production loader first enforces the full root-owned path.
Result<TrustedKeys> ParseAuthorizedUsers(const std::string& text);
// Non-RT, move-only owner. No accidental secret copies; all exits erase owned storage.
class DeviceKey {
public:
    DeviceKey() = default;
    explicit DeviceKey(std::vector<uint8_t>&& bytes);
    ~DeviceKey();
    DeviceKey(const DeviceKey&) = delete;
    DeviceKey& operator=(const DeviceKey&) = delete;
    DeviceKey(DeviceKey&& other) noexcept;
    DeviceKey& operator=(DeviceKey&& other) noexcept;
    const std::vector<uint8_t>& Bytes() const { return bytes_; }
    void Clear() noexcept;
private:
    std::vector<uint8_t> bytes_;
};
// Local root-controlled key only; no generation/provisioning. Raw libsodium 64-byte secret.
Result<DeviceKey> LoadDeviceKey(const std::string& path);
std::string NewUuidV4();
bool IsUuidV7(const std::string& id);
Result<uint64_t> ParseTimestampUs(const std::string& ts);
const char* CommandName(protocol::CommandType type);
Result<protocol::SignedCommand> DecodeCommandMessage(const protocol::Message& message,
                                                     uint16_t frame_type);
protocol::Message NewMessage(protocol::MessageType type, const Clock& clock);

Status ValidateStopCommand(const std::string& device_id, const TrustedKeys&,
                           const protocol::SignedCommand&);
// Pure admission revalidation after asynchronous persistence; no journal or CP access.
bool ValidateStatusMetadata(const std::string& device_id,const protocol::StatusReport&,uint64_t now);
Status ValidateOrdinaryDispatch(const security::Command&,const protocol::StatusReport&,
                               uint64_t status_received,const Clock&,const std::string& expected_boot,
                               uint32_t timeout_max_ms = 60000, uint32_t future_skew_ms = 30000);
struct Admission {
    protocol::Message ack;
    bool dispatch = false;
    bool latch_rejection = false;
    bool estop = false;
    uint64_t deadline_mono_us = 0;
    // An already admitted command with a NEW seq never dispatches again. Its saved terminal
    // result (including Unknown) is returned separately after the acceptance ACK.
    bool has_saved_result = false;
    protocol::Message saved_result;
};
class CommandProcessor {
public:
    CommandProcessor(std::string device_id, TrustedKeys keys, Clock& clock, StateStore& store,
                     size_t max_pending = 128, size_t max_records = 1024,
                     size_t max_bytes = 1048576, uint64_t expiry_skew_ms = 30000,
                     uint32_t timeout_max_ms = 60000, uint32_t future_skew_ms = 30000);
    ~CommandProcessor();
    Status Open();
    void SetDirectOnline(bool online);
    bool SetStatus(const protocol::StatusReport& report);
    Admission Admit(const protocol::SignedCommand& command, Channel channel);
    // Called only AFTER IPC dispatch; failure poisons ordinary admission, never stops.
    void NoteStopDispatched(const protocol::SignedCommand& command);
    // Saves terminal result before publishing. Malformed/mismatched result becomes Unknown.
    Result<protocol::Message> Complete(const protocol::CommandResult& result);
    // On transport ambiguity or timeout, preserve Unknown permanently and never retry dispatch.
    Result<protocol::Message> MarkUnknown(const std::string& command_id, ErrorCode error);
    std::vector<protocol::Message> ExpirePending();
    bool Healthy() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
}  // namespace km3::core
