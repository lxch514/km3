#include "km3/server/storage.hpp"
#include <algorithm>
#include <cctype>
#include <nlohmann/json.hpp>
#include <type_traits>
#include <utility>

namespace km3::server {
namespace {
template <class Fn>
auto Transaction(DatabasePool& pool, Fn&& fn) -> decltype(fn(std::declval<pqxx::work&>())) {
    auto lease = pool.Acquire();
    try {
        pqxx::work tx(lease.Connection());
        if constexpr (std::is_void_v<decltype(fn(tx))>) {
            fn(tx);
            tx.commit();
        } else {
            auto result = fn(tx);
            tx.commit();
            return result;
        }
    } catch (const StorageError&) {
        throw;
    } catch (const pqxx::broken_connection&) {
        lease.Discard();
        throw StorageError(StorageErrorCode::Unavailable,
                           "database connection lost; operation outcome may be unknown");
    } catch (const pqxx::unique_violation&) {
        throw StorageError(StorageErrorCode::Conflict, "database unique constraint conflict");
    } catch (const pqxx::sql_error& error) {
        throw StorageError(StorageErrorCode::Unavailable,
                           "database operation failed; SQLSTATE=" + error.sqlstate());
    } catch (const nlohmann::json::exception&) {
        throw StorageError(StorageErrorCode::InvalidInput, "invalid JSON storage input");
    } catch (const std::exception&) {
        throw StorageError(StorageErrorCode::Unavailable, "database operation outcome unavailable");
    }
}
std::string Json(const std::string& s) {
    return nlohmann::json::parse(s).dump();
}
UserRecord User(const pqxx::row& r) {
    UserRecord u;
    u.id = r["id"].as<std::int64_t>();
    u.username = r["username"].as<std::string>();
    u.email = r["email"].as<std::string>();
    u.password_hash = r["password_hash"].as<std::string>();
    u.role = r["role"].as<std::string>();
    u.status = r["status"].as<std::string>();
    return u;
}
DeviceRecord Device(const pqxx::row& r) {
    DeviceRecord d;
    d.device_id = r["device_id"].as<std::string>();
    d.name = r["name"].as<std::string>();
    d.model = r["model"].as<std::string>();
    d.environment = r["environment"].as<std::string>();
    d.status = r["status"].as<std::string>();
    d.last_seen_ms = r["last_seen_ms"].as<std::int64_t>(0);
    d.state_json = r["state_json"].as<std::string>();
    d.capabilities_json = r["capabilities_json"].as<std::string>();
    return d;
}
const std::string kDevices =
    "SELECT d.*,e.code AS environment,(extract(epoch FROM d.last_seen_at)*1000)::bigint AS "
    "last_seen_ms FROM devices d JOIN environments e ON e.id=d.env_id ";
const std::string kCommands = "SELECT *, (extract(epoch FROM timeout_at)*1000)::bigint AS "
                              "timeout_at_ms FROM device_commands ";
CommandRecord Command(const pqxx::row& r) {
    CommandRecord c;
    c.command_id = r["command_id"].as<std::string>();
    c.device_id = r["device_id"].as<std::string>();
    c.user_id = r["user_id"].as<std::int64_t>(0);
    c.command_type = r["command_type"].as<std::string>();
    c.envelope = r["signed_envelope"].as<std::string>("");
    c.priority = r["priority"].as<int>();
    c.timeout_at_ms = r["timeout_at_ms"].as<std::int64_t>();
    c.status = r["status"].as<std::string>();
    c.attempts = r["attempts"].as<int>();
    c.result_json = r["result"].as<std::string>("null");
    c.error_code = r["error_code"].as<std::string>("");
    c.error_message = r["error_message"].as<std::string>("");
    return c;
}
bool ValidScope(const std::string& s) {
    return s == "view" || s == "control" || s == "estop";
}
void AuditSafe(const nlohmann::json& j) {
    if (j.is_object())
        for (auto i = j.begin(); i != j.end(); ++i) {
            std::string key = i.key();
            std::transform(key.begin(), key.end(), key.begin(),
                           [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            if (key.find("password") != std::string::npos ||
                key.find("ticket") != std::string::npos || key.find("token") != std::string::npos ||
                key.find("private") != std::string::npos || key == "authorization")
                throw StorageError(StorageErrorCode::InvalidInput,
                                   "sensitive audit field rejected");
            AuditSafe(i.value());
        }
    else if (j.is_array())
        for (const auto& v : j) AuditSafe(v);
}
}  // namespace
Store::Store(DatabaseConfig config) : pool_(std::move(config)) {}
bool Store::ProbeWritable() {
    return Transaction(pool_, [](pqxx::work& tx) {
        tx.exec("INSERT INTO readiness_probe(id,checked_at) VALUES(1,now()) ON CONFLICT(id) DO "
                "UPDATE SET checked_at=excluded.checked_at");
        return true;
    });
}
UserRecord Store::CreateUser(const UserRecord& u, bool first_admin_only) {
    if (u.username.empty() || u.email.empty() || u.password_hash.rfind("$argon2id$", 0) != 0 ||
        (u.role != "superadmin" && u.role != "admin" && u.role != "operator" && u.role != "viewer"))
        throw StorageError(StorageErrorCode::InvalidInput, "invalid user record");
    return Transaction(pool_, [&](pqxx::work& tx) {
        if (first_admin_only) {
            tx.exec("SELECT pg_advisory_xact_lock(8273647231234)");
            if (u.role != "superadmin" || !tx.exec("SELECT 1 FROM users LIMIT 1").empty())
                throw StorageError(StorageErrorCode::Conflict,
                                   "first administrator already exists or invalid role");
        }
        return User(tx.exec_params("INSERT INTO users(username,email,password_hash,role,status) "
                                   "VALUES($1,$2,$3,$4,$5) RETURNING *",
                                   u.username, u.email, u.password_hash, u.role, u.status)[0]);
    });
}
std::optional<UserRecord> Store::FindUser(const std::string& username) {
    return Transaction(pool_, [&](pqxx::work& tx) -> std::optional<UserRecord> {
        auto rows = tx.exec_params("SELECT * FROM users WHERE username=$1", username);
        if (rows.empty())
            return {};
        return User(rows[0]);
    });
}
void Store::CreateSession(const std::string& ticket, std::int64_t user_id, std::int64_t expires_ms,
                          const std::string& client_ip) {
    Transaction(pool_, [&](pqxx::work& tx) {
        tx.exec_params("INSERT INTO sessions(session_id,user_id,expires_at,client_ip) "
                       "VALUES($1,$2,to_timestamp($3::double precision/1000),nullif($4,'')::inet)",
                       ticket, user_id, expires_ms, client_ip);
    });
}
std::optional<SessionRecord> Store::FindSession(const std::string& ticket, std::int64_t now_ms) {
    return Transaction(pool_, [&](pqxx::work& tx) -> std::optional<SessionRecord> {
        auto r = tx.exec_params(
            "SELECT u.*, (extract(epoch FROM s.expires_at)*1000)::bigint AS expires_ms FROM "
            "sessions s JOIN users u ON u.id=s.user_id WHERE s.session_id=$1 AND s.revoked_at IS "
            "NULL AND s.expires_at>to_timestamp($2::double precision/1000) AND u.status='active'",
            ticket, now_ms);
        if (r.empty())
            return {};
        return SessionRecord{ticket, User(r[0]), r[0]["expires_ms"].as<std::int64_t>()};
    });
}
bool Store::RevokeSession(const std::string& ticket) {
    return Transaction(pool_, [&](pqxx::work& tx) {
        return tx.exec_params("UPDATE sessions SET revoked_at=now() WHERE session_id=$1 AND "
                              "revoked_at IS NULL",
                              ticket)
                   .affected_rows() > 0;
    });
}
void Store::PutUserKey(std::int64_t user_id, const std::string& key_id,
                       const std::string& spki_der_base64, const std::string& attestation_json) {
    Transaction(pool_, [&](pqxx::work& tx) {
        tx.exec_params("INSERT INTO user_public_keys(user_id,key_id,spki_der_base64,attestation) "
                       "VALUES($1,$2,$3,$4::jsonb) ON CONFLICT(user_id,key_id) DO UPDATE SET "
                       "spki_der_base64=excluded.spki_der_base64,attestation=excluded.attestation",
                       user_id, key_id, spki_der_base64, Json(attestation_json));
    });
}
void Store::UpsertDevice(const DeviceRecord& d) {
    Transaction(pool_, [&](pqxx::work& tx) {
        auto env = tx.exec_params("SELECT id FROM environments WHERE code=$1", d.environment);
        if (env.empty())
            throw StorageError(StorageErrorCode::InvalidInput, "unknown device environment");
        tx.exec_params(
            "INSERT INTO devices(device_id,name,model,env_id,status) VALUES($1,$2,$3,$4,$5) ON "
            "CONFLICT(device_id) DO UPDATE SET "
            "name=excluded.name,model=excluded.model,env_id=excluded.env_id,updated_at=now()",
            d.device_id, d.name, d.model, env[0][0].as<int>(), d.status);
    });
}
std::optional<DeviceRecord> Store::FindDevice(const std::string& id) {
    return Transaction(pool_, [&](pqxx::work& tx) -> std::optional<DeviceRecord> {
        auto r = tx.exec_params(kDevices + "WHERE d.device_id=$1", id);
        if (r.empty())
            return {};
        return Device(r[0]);
    });
}
std::vector<DeviceRecord> Store::ListDevices() {
    return Transaction(pool_, [&](pqxx::work& tx) {
        std::vector<DeviceRecord> out;
        for (auto r : tx.exec(kDevices + "ORDER BY d.device_id")) out.push_back(Device(r));
        return out;
    });
}
void Store::SetDeviceState(const std::string& id, const std::string& status, std::int64_t seen_ms,
                           const std::string& state_json, const std::string& capabilities_json) {
    Transaction(pool_, [&](pqxx::work& tx) {
        tx.exec_params(
            "UPDATE devices SET status=$2,last_seen_at=to_timestamp($3::double "
            "precision/1000),state_json=$4::jsonb,capabilities_json=$5::jsonb,updated_at=now() "
            "WHERE device_id=$1",
            id, status, seen_ms, Json(state_json), Json(capabilities_json));
    });
}
void Store::ResetOnlineDevices() {
    Transaction(pool_, [](pqxx::work& tx) {
        tx.exec("UPDATE devices SET status='offline',updated_at=now() WHERE status='online'");
    });
}
void Store::PutDeviceKey(const std::string& id, const std::string& fingerprint,
                         const std::string& public_key_base64) {
    Transaction(pool_, [&](pqxx::work& tx) {
        tx.exec_params("SELECT pg_advisory_xact_lock(hashtextextended($1,43))", id);
        if (tx.exec_params("SELECT 1 FROM devices WHERE device_id=$1", id).empty())
            throw StorageError(StorageErrorCode::InvalidInput, "device not registered");
        if (tx.exec_params("SELECT octet_length(decode($1,'base64'))", public_key_base64)[0][0]
                .as<int>() != 32)
            throw StorageError(StorageErrorCode::InvalidInput,
                               "Ed25519 public key must be 32 bytes");
        tx.exec_params("UPDATE device_public_keys SET revoked_at=now() WHERE device_id=$1 AND "
                       "revoked_at IS NULL",
                       id);
        tx.exec_params("INSERT INTO device_public_keys(device_id,fingerprint,public_key) "
                       "VALUES($1,$2,decode($3,'base64')) ON CONFLICT(device_id,fingerprint) DO "
                       "UPDATE SET public_key=excluded.public_key,revoked_at=NULL,valid_from=now()",
                       id, fingerprint, public_key_base64);
    });
}
std::optional<std::string> Store::GetDeviceKey(const std::string& id) {
    return Transaction(pool_, [&](pqxx::work& tx) -> std::optional<std::string> {
        auto r = tx.exec_params(
            "SELECT encode(public_key,'base64') FROM device_public_keys WHERE device_id=$1 AND "
            "revoked_at IS NULL AND valid_from<=now() ORDER BY valid_from DESC LIMIT 1",
            id);
        if (r.empty())
            return {};
        return r[0][0].as<std::string>();
    });
}
void Store::GrantDeviceAccess(std::int64_t user, const std::string& id, const std::string& scope) {
    if (!ValidScope(scope))
        throw StorageError(StorageErrorCode::InvalidInput, "invalid device scope");
    Transaction(pool_, [&](pqxx::work& tx) {
        tx.exec_params("INSERT INTO user_device_access(user_id,device_id,scope) VALUES($1,$2,$3) "
                       "ON CONFLICT DO NOTHING",
                       user, id, scope);
    });
}
bool Store::HasDeviceAccess(std::int64_t user, const std::string& id, const std::string& scope) {
    if (!ValidScope(scope))
        return false;
    return Transaction(pool_, [&](pqxx::work& tx) {
        return !tx.exec_params("SELECT 1 FROM user_device_access WHERE user_id=$1 AND device_id=$2 "
                               "AND scope=$3",
                               user, id, scope)
                    .empty();
    });
}
InsertCommandResult Store::InsertCommand(const CommandRecord& c, std::size_t queue_limit) {
    if (c.priority < 1 || c.priority > 5 ||
        (c.priority == 1 ? (c.status != "pending" && c.status != "failed")
                         : (c.status != "queued" && c.status != "failed")) ||
        c.envelope.empty())
        throw StorageError(StorageErrorCode::InvalidInput, "invalid command storage state");
    return Transaction(pool_, [&](pqxx::work& tx) {
        // UUID dedup serialization is independent of ordinary per-device admission.
        // No devices row lock: FK key-share inserts for urgent STOP stay independent.
        tx.exec_params("SELECT pg_advisory_xact_lock(hashtextextended($1,0))",
                       "km3-command:" + c.command_id);
        auto old = tx.exec_params(kCommands + "WHERE command_id=$1::uuid", c.command_id);
        if (!old.empty()) {
            auto existing = Command(old[0]);
            return existing.envelope == c.envelope && existing.device_id == c.device_id &&
                           existing.user_id == c.user_id &&
                           existing.timeout_at_ms == c.timeout_at_ms &&
                           existing.priority == c.priority &&
                           existing.command_type == c.command_type
                       ? InsertCommandResult::Duplicate
                       : InsertCommandResult::Conflict;
        }
        if (c.priority > 1 && c.status == "queued") {
            tx.exec_params("SELECT pg_advisory_xact_lock(hashtextextended($1,0))",
                           "km3-ordinary-device:" + c.device_id);
            auto count =
                tx.exec_params("SELECT count(*) FROM device_commands WHERE device_id=$1 "
                               "AND priority>1 AND status IN ('queued','pending','sent','acked')",
                               c.device_id)[0][0]
                    .as<std::uint64_t>();
            if (count >= queue_limit)
                return InsertCommandResult::QueueFull;
        }
        auto initial_result = nlohmann::json::parse(c.result_json);
        if (c.status == "failed" && initial_result.is_null()) {
            initial_result = {
                {"command_id", c.command_id},
                {"success", false},
                {"error_code", c.error_code},
                {"message", c.error_message},
                {"data", {{"execution_state", "failed"}, {"completion_basis", "unconfirmed"}}}};
        }
        tx.exec_params(
            "INSERT INTO "
            "device_commands(command_id,device_id,user_id,command_type,command_data,"
            "signed_envelope,priority,status,timeout_at,error_code,error_message,result,completed_"
            "at) "
            "VALUES($1::uuid,$2,$3,$4,$5::jsonb,$6,$7,$8,to_timestamp($9::double "
            "precision/1000),nullif($10,''),nullif($11,''),nullif($12,'null')::jsonb,CASE WHEN "
            "$8::varchar='failed' THEN now() ELSE NULL END)",
            c.command_id, c.device_id, c.user_id, c.command_type, Json(c.envelope), c.envelope,
            c.priority, c.status, c.timeout_at_ms, c.error_code, c.error_message,
            initial_result.dump());
        return InsertCommandResult::Inserted;
    });
}
std::optional<CommandRecord> Store::FindCommand(const std::string& id) {
    return Transaction(pool_, [&](pqxx::work& tx) -> std::optional<CommandRecord> {
        auto r = tx.exec_params(kCommands + "WHERE command_id=$1::uuid", id);
        if (r.empty())
            return {};
        return Command(r[0]);
    });
}
std::vector<CommandRecord> Store::PendingCommands(const std::string& device, std::int64_t now_ms) {
    return Transaction(pool_, [&](pqxx::work& tx) {
        std::vector<CommandRecord> out;
        for (auto r : tx.exec_params(
                 kCommands + "WHERE device_id=$1 AND priority>1 AND status IN "
                             "('pending','queued','sent','acked') AND "
                             "signed_envelope IS NOT NULL AND timeout_at>to_timestamp($2::double "
                             "precision/1000) ORDER BY priority,created_at",
                 device, now_ms))
            out.push_back(Command(r));
        return out;
    });
}
std::optional<CommandAttempt> Store::MarkSent(const std::string& id, const std::string& source,
                                              std::int64_t actual_sent_ms) {
    if (source.empty() || source.size() > 40)
        throw StorageError(StorageErrorCode::InvalidInput, "invalid command attempt source");
    return Transaction(pool_, [&](pqxx::work& tx) -> std::optional<CommandAttempt> {
        // Serialize source lookup and creation so retrying an uncertain commit does not
        // manufacture a new send. A new transport connection uses a different source.
        if (tx.exec_params("SELECT 1 FROM device_commands WHERE command_id=$1::uuid FOR UPDATE", id)
                .empty())
            return {};
        auto previous = tx.exec_params(
            "SELECT attempt FROM command_attempts WHERE command_id=$1::uuid AND source=$2", id,
            source);
        if (!previous.empty())
            return CommandAttempt{id, source, previous[0][0].as<int>()};
        auto r = tx.exec_params(
            "UPDATE device_commands SET attempts=attempts+1,"
            "status=CASE WHEN status='failed' THEN 'failed' WHEN status='acked' THEN 'acked' ELSE "
            "'sent' END,"
            "result=CASE WHEN status='failed' THEN "
            "jsonb_set(result,'{data,execution_state}','\"unknown\"'::jsonb) ELSE result END,"
            "sent_at=to_timestamp($2::double precision/1000) WHERE command_id=$1::uuid AND "
            "timeout_at>to_timestamp($2::double precision/1000) AND "
            "(status IN ('queued','pending','sent','acked') OR "
            "(priority=1 AND status='failed' AND error_code='ECOMMAND_TIMEOUT' AND attempts=0 AND "
            "result_received_at IS NULL)) RETURNING attempts",
            id, actual_sent_ms);
        if (r.empty())
            return {};
        int number = r[0][0].as<int>();
        tx.exec_params("INSERT INTO command_attempts(command_id,attempt,source,sent_at) "
                       "VALUES($1::uuid,$2,$3,to_timestamp($4::double precision/1000))",
                       id, number, source, actual_sent_ms);
        return CommandAttempt{id, source, number};
    });
}
std::optional<CommandAttempt> Store::FindAttempt(const std::string& command_id,
                                                 const std::string& source) {
    return Transaction(pool_, [&](pqxx::work& tx) -> std::optional<CommandAttempt> {
        auto rows = tx.exec_params(
            "SELECT attempt FROM command_attempts WHERE command_id=$1::uuid AND source=$2",
            command_id, source);
        if (rows.empty())
            return {};
        return CommandAttempt{command_id, source, rows[0][0].as<int>()};
    });
}
bool Store::RecordAck(const CommandAttempt& attempt, bool accepted, const std::string& error,
                      const std::string& message) {
    return Transaction(pool_, [&](pqxx::work& tx) {
        auto locked = tx.exec_params(
            "SELECT attempts,status FROM device_commands WHERE command_id=$1::uuid FOR UPDATE",
            attempt.command_id);
        if (locked.empty())
            return false;
        auto r = tx.exec_params(
            "UPDATE command_attempts SET "
            "ack_accepted=$4,acked_at=now(),error_code=nullif($5,''),error_message=nullif($6,'') "
            "WHERE command_id=$1::uuid AND attempt=$2 AND source=$3 AND ack_accepted IS NULL",
            attempt.command_id, attempt.number, attempt.source, accepted, error, message);
        if (r.affected_rows() == 0)
            return false;
        // Rejection after a retransmission proves nothing about the first execution.
        if (accepted)
            tx.exec_params("UPDATE device_commands SET status='acked',acked_at=now() WHERE "
                           "command_id=$1::uuid AND status IN ('queued','pending','sent','acked')",
                           attempt.command_id);
        else if (attempt.number == 1 && locked[0]["attempts"].as<int>() == 1)
            tx.exec_params("UPDATE device_commands SET "
                           "status='failed',completed_at=now(),error_code=$2,error_message=$3 "
                           "WHERE command_id=$1::uuid AND status IN ('queued','pending','sent')",
                           attempt.command_id, error, message);
        else
            tx.exec_params("UPDATE device_commands SET "
                           "result=jsonb_build_object('command_id',command_id,'success',false,'"
                           "error_code',$2::text,'message',$3::text,'data',jsonb_build_object('"
                           "execution_state','unknown','completion_basis','unconfirmed')) WHERE "
                           "command_id=$1::uuid AND status IN ('sent','acked')",
                           attempt.command_id, error, message);
        return true;
    });
}
bool Store::CompleteCommand(const std::string& id, bool success, const std::string& result_json) {
    return Transaction(pool_, [&](pqxx::work& tx) {
        const auto result = nlohmann::json::parse(result_json);
        const std::string error = success ? "" : result.value("error_code", std::string());
        const std::string message =
            success ? "" : result.value("message", result.value("error_message", std::string()));
        const auto changed = tx.exec_params(
            "UPDATE device_commands SET status=$2,result=$3::jsonb,completed_at=now(),"
            "result_received_at=now(),error_code=nullif($4,''),error_message=nullif($5,'') "
            "WHERE command_id=$1::uuid AND result_received_at IS NULL "
            "AND status IN ('queued','pending','sent','acked')",
            id, success ? "completed" : "failed", result.dump(), error, message).affected_rows();
        if (changed != 0)
            return true;
        auto terminal = tx.exec_params(
            "SELECT status FROM device_commands WHERE command_id=$1::uuid "
            "AND status IN ('completed','failed','timeout','cancelled')", id);
        if (!terminal.empty())
            tx.exec_params("INSERT INTO audit_logs(action,target,detail) VALUES "
                           "('command_result_ignored',$1,$2::jsonb)", id,
                           nlohmann::json{{"terminal_status", terminal[0][0].as<std::string>()},
                                          {"reported_success", success}}.dump());
        return false;
    });
}
std::vector<CommandRecord> Store::ExpireCommands(std::int64_t now_ms) {
    return Transaction(pool_, [&](pqxx::work& tx) {
        auto rows = tx.exec_params(
            "UPDATE device_commands SET "
            "status='failed',completed_at=now(),error_code='ECOMMAND_TIMEOUT',error_message="
            "'command deadline "
            "expired',result=jsonb_build_object('command_id',command_id,'success',false,'error_"
            "code','ECOMMAND_TIMEOUT','message','command deadline expired','data',jsonb_build_"
            "object('execution_state',CASE WHEN attempts>0 THEN 'unknown' ELSE "
            "'failed' END,'completion_basis','unconfirmed')) WHERE status IN "
            "('queued','pending','sent','acked') AND "
            "timeout_at<=to_timestamp($1::double precision/1000) RETURNING "
            "*,(extract(epoch FROM timeout_at)*1000)::bigint AS timeout_at_ms",
            now_ms);
        std::vector<CommandRecord> out;
        for (auto r : rows) out.push_back(Command(r));
        return out;
    });
}
void Store::Audit(std::optional<std::int64_t> user, const std::string& action,
                  const std::string& target, const std::string& detail_json) {
    Transaction(pool_, [&](pqxx::work& tx) {
        auto detail = nlohmann::json::parse(detail_json);
        AuditSafe(detail);
        if (user)
            tx.exec_params(
                "INSERT INTO audit_logs(user_id,action,target,detail) VALUES($1,$2,$3,$4::jsonb)",
                *user, action, target, detail.dump());
        else
            tx.exec_params("INSERT INTO audit_logs(action,target,detail) VALUES($1,$2,$3::jsonb)",
                           action, target, detail.dump());
    });
}
}  // namespace km3::server
