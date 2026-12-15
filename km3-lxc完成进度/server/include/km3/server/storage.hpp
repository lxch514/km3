#pragma once

#include "km3/server/database_pool.hpp"
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace km3::server {

struct UserRecord {
    std::int64_t id = 0;
    std::string username, email, password_hash, role = "operator", status = "active";
};
struct SessionRecord {
    std::string ticket;
    UserRecord user;
    std::int64_t expires_ms = 0;
};
struct DeviceRecord {
    std::string device_id, name, model, environment = "test", status = "offline";
    std::int64_t last_seen_ms = 0;
    std::string state_json = "{}", capabilities_json = "[]";
};
struct CommandRecord {
    std::string command_id, device_id;
    std::int64_t user_id = 0;
    std::string command_type, envelope;
    int priority = 5;
    std::int64_t timeout_at_ms = 0;
    std::string status = "queued";
    int attempts = 0;
    std::string result_json = "null";
    std::string error_code, error_message;
};
struct CommandAttempt {
    std::string command_id, source;
    int number = 0;
};
enum class InsertCommandResult { Inserted, Duplicate, Conflict, QueueFull };
struct MonthPartition {
    std::string name, from_utc, to_utc;
};
std::vector<MonthPartition> MonthlyPartitions(std::int64_t now_ms, int months_ahead);
// Removes only a complete *outer* BEGIN/COMMIT pair; rejects transaction controls elsewhere.
std::string MigrationBody(const std::string& sql);

class Store {
public:
    explicit Store(DatabaseConfig config);
    void Migrate(const std::string& directory);
    void EnsurePartitions(std::int64_t now_ms, int months_ahead = 2);
    bool ProbeWritable();
    UserRecord CreateUser(const UserRecord& user, bool first_admin_only = false);
    std::optional<UserRecord> FindUser(const std::string& username);
    void CreateSession(const std::string& ticket, std::int64_t user_id, std::int64_t expires_ms,
                       const std::string& client_ip = "");
    std::optional<SessionRecord> FindSession(const std::string& ticket, std::int64_t now_ms);
    bool RevokeSession(const std::string& ticket);
    void PutUserKey(std::int64_t user_id, const std::string& key_id,
                    const std::string& spki_der_base64, const std::string& attestation_json);
    void UpsertDevice(const DeviceRecord& device);
    std::optional<DeviceRecord> FindDevice(const std::string& device_id);
    std::vector<DeviceRecord> ListDevices();
    void SetDeviceState(const std::string& device_id, const std::string& status,
                        std::int64_t seen_ms, const std::string& state_json,
                        const std::string& capabilities_json);
    void ResetOnlineDevices();
    void PutDeviceKey(const std::string& device_id, const std::string& fingerprint,
                      const std::string& public_key_base64);
    std::optional<std::string> GetDeviceKey(const std::string& device_id);
    void GrantDeviceAccess(std::int64_t user_id, const std::string& device_id,
                           const std::string& scope);
    // Only explicit ownership. Domain combines this with the single HasPermission matrix.
    bool HasDeviceAccess(std::int64_t user_id, const std::string& device_id,
                         const std::string& scope);
    InsertCommandResult InsertCommand(const CommandRecord& command, std::size_t queue_limit);
    std::optional<CommandRecord> FindCommand(const std::string& command_id);
    std::vector<CommandRecord> PendingCommands(const std::string& device_id, std::int64_t now_ms);
    // source identifies one actual send; repeating it returns the same attempt.
    // P1 passes the real dispatch wall time even when persistence occurs after expiry.
    std::optional<CommandAttempt> MarkSent(const std::string& command_id, const std::string& source,
                                           std::int64_t now_ms);
    std::optional<CommandAttempt> FindAttempt(const std::string& command_id,
                                              const std::string& source);
    bool RecordAck(const CommandAttempt& attempt, bool accepted, const std::string& error_code,
                   const std::string& error_message);
    bool CompleteCommand(const std::string& command_id, bool success,
                         const std::string& result_json);
    std::vector<CommandRecord> ExpireCommands(std::int64_t now_ms);
    void Audit(std::optional<std::int64_t> user_id, const std::string& action,
               const std::string& target, const std::string& detail_json);
    DatabasePool& Pool() { return pool_; }

private:
    DatabasePool pool_;
};

}  // namespace km3::server
