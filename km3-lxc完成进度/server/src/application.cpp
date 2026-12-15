#include "km3/server/application.hpp"
#include "km3/security.hpp"
#include "km3/server/auth.hpp"
#include "km3/server/command_service.hpp"
#include "km3/server/device_service.hpp"
#include "km3/server/permission.hpp"
#include <algorithm>
#include <atomic>
#include <map>
#include <mutex>
#include <set>
#include <sodium.h>
#include <stdexcept>
#include <utility>

namespace km3::server {
using Json = nlohmann::json;
namespace {
HttpResponse Reply(unsigned status, const Json& body) {
    const bool success = status < 400;
    Json error = nullptr;
    if (!success)
        error = {{"code", body.value("error_code", std::string("EINTERNAL"))},
                 {"message", body.value("message", body.value("error_code", std::string("EINTERNAL")))}};
    return {status,
            Json{{"success", success},
                 {"data", success ? body : Json(nullptr)},
                 {"error", error},
                 {"ts", Timestamp(WallTimeMs())}}
                .dump(),
            "application/json"};
}
HttpResponse Error(unsigned status, const std::string& code) {
    return Reply(status, {{"error_code", code}});
}
Json DeviceJson(const DeviceRecord& d) {
    return {{"device_id", d.device_id},     {"name", d.name},     {"model", d.model},
            {"environment", d.environment}, {"status", d.status}, {"last_seen_ms", d.last_seen_ms}};
}
bool KnownRole(const std::string& role) {
    return role == "superadmin" || role == "admin" || role == "operator" || role == "viewer";
}
std::string SubscriptionDevice(const Json& p) {
    if (p.contains("device_id") && p["device_id"].is_string())
        return p["device_id"];
    if (!p.contains("topic") || !p["topic"].is_string())
        return {};
    std::string topic = p["topic"];
    const std::string prefix = "device/", suffix = "/status";
    if (topic.rfind(prefix, 0) == 0 && topic.size() > prefix.size() + suffix.size() &&
        topic.compare(topic.size() - suffix.size(), suffix.size(), suffix) == 0)
        return topic.substr(prefix.size(), topic.size() - prefix.size() - suffix.size());
    return {};
}
}  // namespace
struct Application::Impl {
    struct DeviceConnection {
        WsCallbacks callbacks;
        std::string device_id, nonce, challenge_ts, source;
        std::int64_t opened = MonotonicTimeMs(), challenge_deadline = 0, last_hb = 0, next_hb = 0;
        bool authenticated = false, consumed = false;
        std::uint32_t hb_sequence = 0;
        std::map<std::string, CommandAttempt> attempts;
    };
    struct FrontendConnection {
        WsCallbacks callbacks;
        std::string authorization;
        std::set<std::string> subscriptions;
    };
    struct Emergency {
        CommandRecord record;
        ConnectionId connection = 0;
        std::string source;
        std::int64_t sent_wall_ms = 0;
        std::optional<CommandAttempt> attempt;
        bool persisted = false, persisting = false, admitted = false, ready_to_persist = false;
        std::vector<std::pair<std::string, Json>> early;
    };
    std::map<std::string, Emergency> emergencies;
    Store& store;
    Config config;
    AuthService auth;
    CommandService commands;
    // Only registries. Never held across DB, cryptography, Send or Close.
    std::mutex mutex;
    std::map<ConnectionId, DeviceConnection> devices;
    std::map<std::string, ConnectionId> online, pending_offline;
    std::map<ConnectionId, FrontendConnection> frontends;
    // Device lifecycle DB updates are serialized independently of all network heartbeats.
    std::map<std::string, std::shared_ptr<std::mutex>> lifecycle;
    std::int64_t next_scan = 0, next_partitions = 0;
    std::atomic<bool> initialized{false}, partition_degraded{true};
    Impl(Store& s, Config c)
        : store(s), config(std::move(c)), auth(store, config.rate_limit_per_min),
          commands(store, config.max_command_queue, config.timeout_max_ms, config.future_skew_ms) {}
    std::shared_ptr<std::mutex> DeviceLock(const std::string& device) {
        std::lock_guard<std::mutex> guard(mutex);
        auto& entry = lifecycle[device];
        if (!entry)
            entry = std::make_shared<std::mutex>();
        return entry;
    }
    bool IsOnline(const std::string& device) {
        std::lock_guard<std::mutex> guard(mutex);
        auto active = online.find(device);
        if (active == online.end())
            return false;
        auto peer = devices.find(active->second);
        return peer != devices.end() && peer->second.authenticated &&
               MonotonicTimeMs() - peer->second.last_hb <= config.heartbeat_timeout_ms;
    }
    std::string EffectiveStatus(const DeviceRecord& device) {
        return device.status == "online" && !IsOnline(device.device_id) ? "offline" : device.status;
    }
    void PersistOffline(const std::string& device) {
        auto lifecycle_guard = DeviceLock(device);
        std::lock_guard<std::mutex> serialize(*lifecycle_guard);
        {
            std::lock_guard<std::mutex> guard(mutex);
            if (online.count(device)) {
                pending_offline.erase(device);
                return;
            }
        }
        auto record = store.FindDevice(device);
        if (record)
            store.SetDeviceState(device, "offline", record->last_seen_ms, record->state_json,
                                 record->capabilities_json);
        std::lock_guard<std::mutex> guard(mutex);
        pending_offline.erase(device);
    }
    bool Allowed(const UserRecord& user, const std::string& device, const std::string& scope) {
        if (!KnownRole(user.role))
            return false;
        const auto role = RoleFromString(user.role);
        const auto action = scope == "view" ? Action::ViewDeviceStatus : Action::SendControlCommand;
        if (!HasPermission(role, action))
            return false;
        auto record = store.FindDevice(device);
        if (!record || record->environment != config.environment)
            return false;
        return role == Role::SuperAdmin || store.HasDeviceAccess(user.id, device, scope);
    }
    void AuditFailure(const std::string& device, const std::string& reason) {
        const auto target = device.size() <= 50 && device.find('\0') == std::string::npos
                                ? device
                                : std::string("invalid-device-id");
        store.Audit(std::nullopt, "device_auth_failed", target, Json{{"reason", reason}}.dump());
    }
    void CloseDevice(ConnectionId id, std::uint16_t code, const std::string& reason) {
        WsCallbacks cb;
        {
            std::lock_guard<std::mutex> guard(mutex);
            auto it = devices.find(id);
            if (it == devices.end())
                return;
            cb = it->second.callbacks;
        }
        if (cb.close)
            cb.close(code, reason);
    }
    void FailAuth(ConnectionId id, const std::string& device, const std::string& reason) {
        AuditFailure(device, reason);
        WsCallbacks cb;
        {
            std::lock_guard<std::mutex> guard(mutex);
            auto it = devices.find(id);
            if (it == devices.end())
                return;
            it->second.consumed = true;
            cb = it->second.callbacks;
        }
        if (cb.send)
            cb.send(Envelope("auth_fail", {{"error_code", "EUNAUTHORIZED"}}), true);
        if (cb.close)
            cb.close(4001, "device authentication failed");
    }
    void PushState(const CommandRecord& command) {
        Push(command.device_id, "command_state", CommandService::State(command));
    }
    void Push(const std::string& device, const std::string& type, const Json& payload) {
        std::vector<std::pair<ConnectionId, FrontendConnection>> peers;
        {
            std::lock_guard<std::mutex> guard(mutex);
            for (const auto& entry : frontends)
                if (entry.second.subscriptions.count(device))
                    peers.push_back(entry);
        }
        for (const auto& [id, peer] : peers) {
            auto session = auth.Authenticate(peer.authorization);
            if (!session) {
                if (peer.callbacks.close)
                    peer.callbacks.close(4001, "session expired or revoked");
                continue;
            }
            if (!Allowed(session->user, device, "view")) {
                if (peer.callbacks.close)
                    peer.callbacks.close(4002, "device access denied");
                continue;
            }
            // A disconnect/unsubscribe that raced DB lookup must not restore a subscription.
            {
                std::lock_guard<std::mutex> guard(mutex);
                auto it = frontends.find(id);
                if (it == frontends.end() || !it->second.subscriptions.count(device))
                    continue;
            }
            if (peer.callbacks.send)
                peer.callbacks.send(Envelope(type, payload), false);
        }
    }
    void Dispatch(const CommandRecord& record) {
        WsCallbacks cb;
        ConnectionId id = 0;
        std::string source;
        {
            std::lock_guard<std::mutex> guard(mutex);
            auto oi = online.find(record.device_id);
            if (oi == online.end())
                return;
            id = oi->second;
            auto di = devices.find(id);
            if (di == devices.end() || !di->second.authenticated)
                return;
            cb = di->second.callbacks;
            source = di->second.source;
        }
        auto attempt = store.MarkSent(record.command_id, source, WallTimeMs());
        if (!attempt)
            return;
        {
            std::lock_guard<std::mutex> guard(mutex);
            auto di = devices.find(id);
            auto oi = online.find(record.device_id);
            if (di == devices.end() || oi == online.end() || oi->second != id)
                return;
            di->second.attempts[record.command_id] = *attempt;
        }
        // Exact original bytes are authoritative; never rebuild a signed payload.
        if (!cb.send || !cb.send(record.envelope, record.priority == 1)) {
            if (cb.close)
                cb.close(1013, "outbound capacity exceeded");
        }
        auto changed = store.FindCommand(record.command_id);
        if (changed)
            PushState(*changed);
    }
    void ApplyDeviceEvent(ConnectionId connection, const std::string& device,
                          const std::string& type, const Json& payload) {
        const std::string command_id = payload.at("command_id");
        std::optional<CommandAttempt> attempt;
        std::string source;
        {
            std::lock_guard<std::mutex> guard(mutex);
            auto emergency = emergencies.find(command_id);
            if (emergency != emergencies.end() && !emergency->second.persisted &&
                emergency->second.connection == connection &&
                emergency->second.record.device_id == device) {
                auto& early = emergency->second.early;
                if (early.size() < 16)
                    early.emplace_back(type, payload);
                else if (type == "result" &&
                         std::none_of(early.begin(), early.end(),
                                      [](const auto& event) { return event.first == "result"; }))
                    early.back() = {type, payload};
                return;
            }
            auto peer = devices.find(connection);
            if (peer == devices.end())
                return;
            source = peer->second.source;
            auto found = peer->second.attempts.find(command_id);
            if (found != peer->second.attempts.end())
                attempt = found->second;
        }
        auto command = store.FindCommand(command_id);
        if (!command || command->device_id != device)
            throw std::invalid_argument("foreign command");
        if (!attempt)
            attempt = store.FindAttempt(command_id, source);
        if (!attempt)
            throw std::invalid_argument("unsent event");
        if (type == "ack")
            store.RecordAck(*attempt, payload.at("accepted"),
                            payload.value("error_code", std::string()),
                            payload.value("message", std::string()));
        else
            store.CompleteCommand(command_id, payload.at("success"), payload.dump());
        auto changed = store.FindCommand(command_id);
        if (changed) {
            PushState(*changed);
            if (changed->status == "completed" || changed->status == "failed" ||
                changed->status == "timeout" || changed->status == "cancelled") {
                std::lock_guard<std::mutex> guard(mutex);
                auto peer = devices.find(connection);
                if (peer != devices.end())
                    peer->second.attempts.erase(command_id);
            }
        }
    }
    void PersistEmergency(const std::string& command_id) {
        Emergency entry;
        {
            std::lock_guard<std::mutex> guard(mutex);
            auto it = emergencies.find(command_id);
            if (it == emergencies.end() || it->second.persisted || it->second.persisting ||
                !it->second.ready_to_persist)
                return;
            it->second.persisting = true;
            entry = it->second;
        }
        try {
            auto inserted = store.InsertCommand(entry.record, config.max_command_queue);
            if (inserted == InsertCommandResult::Conflict ||
                inserted == InsertCommandResult::QueueFull)
                throw std::runtime_error("emergency persistence conflict");
            auto attempt = entry.attempt;
            if (entry.connection != 0 && !attempt) {
                attempt = store.MarkSent(command_id, entry.source, entry.sent_wall_ms);
                if (!attempt)
                    throw std::runtime_error("emergency attempt persistence unavailable");
            }
            {
                std::lock_guard<std::mutex> guard(mutex);
                auto& current = emergencies.at(command_id);
                current.attempt = attempt;
                auto peer = devices.find(entry.connection);
                if (peer != devices.end() && attempt)
                    peer->second.attempts[command_id] = *attempt;
            }
            // Idempotent audit may be retried after uncertain DB outcomes; it never resends.
            store.Audit(entry.record.user_id, "emergency_submitted", entry.record.device_id,
                        Json{{"command_id", command_id}}.dump());
            for (;;) {
                std::pair<std::string, Json> event;
                {
                    std::lock_guard<std::mutex> guard(mutex);
                    auto& current = emergencies.at(command_id);
                    if (current.early.empty()) {
                        current.persisted = true;
                        current.persisting = false;
                        break;
                    }
                    event = current.early.front();
                }
                if (!attempt)
                    throw std::runtime_error("emergency event has no attempt");
                const auto& [type, payload] = event;
                // A closed transport cannot erase the association of an authenticated early event.
                if (type == "ack")
                    store.RecordAck(*attempt, payload.at("accepted"),
                                    payload.value("error_code", std::string()),
                                    payload.value("message", std::string()));
                else
                    store.CompleteCommand(command_id, payload.at("success"), payload.dump());
                auto changed = store.FindCommand(command_id);
                if (changed)
                    PushState(*changed);
                // Remove only after all preceding DB work has returned. On failure the same
                // event is retried; Store's ACK/RESULT updates are idempotent.
                std::lock_guard<std::mutex> guard(mutex);
                auto& current = emergencies.at(command_id);
                current.early.erase(current.early.begin());
                if (changed && (changed->status == "completed" || changed->status == "failed" ||
                                changed->status == "timeout" || changed->status == "cancelled")) {
                    auto peer = devices.find(entry.connection);
                    if (peer != devices.end())
                        peer->second.attempts.erase(command_id);
                }
            }
        } catch (...) {
            std::lock_guard<std::mutex> guard(mutex);
            auto it = emergencies.find(command_id);
            if (it != emergencies.end())
                it->second.persisting = false;
            // Persistence retry never resends the emergency.
            throw;
        }
    }
    HttpResponse SubmitEmergency(const UserRecord& user, const std::string& text,
                                 const protocol::SignedCommand& parsed) {
        const auto& command = parsed.command;
        auto timestamp = ParseTimestampMs(command.ts);
        if (!timestamp || !IsCommandUuidV7(command.command_id))
            return Error(400, "EINVALID_REQUEST");
        auto historical = store.FindCommand(command.command_id);
        if (historical) {
            if (historical->envelope != text || historical->device_id != command.device_id ||
                historical->user_id != user.id)
                return Error(409, "ECONFIG_CONFLICT");
            return Reply(200, CommandService::State(*historical));
        }
        CommandRecord record;
        record.command_id = command.command_id;
        record.device_id = command.device_id;
        record.user_id = user.id;
        record.command_type = command.command_type;
        record.envelope = text;
        record.priority = 1;
        record.timeout_at_ms = *timestamp + command.timeout_ms;
        record.status = "pending";
        if (record.timeout_at_ms <= WallTimeMs()) {
            record.status = "failed";
            record.error_code = "ECOMMAND_TIMEOUT";
        }
        WsCallbacks callbacks;
        ConnectionId connection = 0;
        std::string source;
        {
            std::lock_guard<std::mutex> guard(mutex);
            auto previous = emergencies.find(record.command_id);
            if (previous != emergencies.end()) {
                if (previous->second.record.envelope != text ||
                    previous->second.record.user_id != user.id)
                    return Error(409, "ECONFIG_CONFLICT");
                return Reply(200, CommandService::State(previous->second.record));
            }
            auto oi = online.find(record.device_id);
            if (oi != online.end()) {
                auto peer = devices.find(oi->second);
                if (peer != devices.end() && peer->second.authenticated) {
                    connection = oi->second;
                    callbacks = peer->second.callbacks;
                    source = peer->second.source;
                }
            }
            if (!connection && record.status == "pending") {
                record.status = "failed";
                record.error_code = "EDEVICE_OFFLINE";
            }
            Emergency entry;
            entry.record = record;
            entry.source = source;
            entry.connection = record.status == "pending" ? connection : 0;
            emergencies.emplace(record.command_id, std::move(entry));
        }
        // No database write, audit or ordinary command queue precedes this urgent send.
        if (record.status == "pending" && callbacks.send) {
            {
                std::lock_guard<std::mutex> guard(mutex);
                emergencies.at(record.command_id).sent_wall_ms = WallTimeMs();
            }
            bool admitted = callbacks.send(text, true);
            {
                std::lock_guard<std::mutex> guard(mutex);
                emergencies.at(record.command_id).admitted = admitted;
            }
            if (!admitted && callbacks.close)
                callbacks.close(1013, "urgent outbound capacity exceeded");
        }
        {
            std::lock_guard<std::mutex> guard(mutex);
            emergencies.at(record.command_id).ready_to_persist = true;
        }
        // No post-send database work occupies the urgent transport worker.
        record.result_json =
            Json{{"command_id", record.command_id},
                 {"success", false},
                 {"data",
                  {{"execution_state", record.status == "pending" ? "unknown" : "failed"},
                   {"completion_basis", "unconfirmed"}}},
                 {"message", record.status == "pending"
                                 ? "emergency dispatched; confirmation pending"
                                 : "emergency not dispatched"}}
                .dump();
        {
            std::lock_guard<std::mutex> guard(mutex);
            auto current = emergencies.find(record.command_id);
            if (current != emergencies.end())
                current->second.record.result_json = record.result_json;
        }

        return Reply(202, CommandService::State(record));
    }
    HttpResponse Submit(const UserRecord& user, const std::string& text,
                        const std::string& device) {
        auto parsed = protocol::ParseCommandEnvelope(text);
        if (!parsed || parsed.value().command.device_id != device)
            return Error(400, "EINVALID_REQUEST");
        const auto scope = parsed.value().estop ? "estop" : "control";
        if (!Allowed(user, device, scope))
            return Error(403, "EPERMISSION");
        // Clearing the latch is exclusively a device-authorized direct path A operation.
        if (parsed.value().command.command_type == "estop.clear")
            return Reply(422, {{"error_code", "ECOMMAND_REJECTED"},
                               {"message", "解除急停锁存仅允许通过路径 A 直连设备"}});
        if (parsed.value().estop)
            return SubmitEmergency(user, text, parsed.value());
        auto admitted = commands.Submit(text, user.id, device, IsOnline(device));
        if (!admitted.command)
            return Error(admitted.http_status, admitted.error_code);
        if (admitted.inserted) {
            store.Audit(user.id, "command_submitted", device,
                        Json{{"command_id", admitted.command->command_id}}.dump());
            if (admitted.command->status == "queued" || admitted.command->status == "pending")
                Dispatch(*admitted.command);
            auto latest = store.FindCommand(admitted.command->command_id);
            if (latest)
                admitted.command = latest;
            PushState(*admitted.command);
        }
        return Reply(admitted.http_status, CommandService::State(*admitted.command));
    }
};
Application::Application(Store& store, Config config)
    : impl_(std::make_unique<Impl>(store, std::move(config))) {}
Application::~Application() = default;
bool Application::IsUrgentMessage(std::string_view text) {
    const auto parsed = protocol::ParseCommandEnvelope(text);
    return parsed && parsed.value().estop;
}
std::string Application::OverloadResponse(std::string_view text) {
    Json context = Json::object();
    try {
        auto e = ParseEnvelope(std::string(text));
        context["message_id"] = e["id"];
        if (e["payload"].contains("command_id") && e["payload"]["command_id"].is_string())
            context["command_id"] = e["payload"]["command_id"];
    } catch (const std::exception&) {
    }
    return Envelope("error", {{"error_code", "ERATE_LIMIT"},
                              {"message", "server ingress capacity exceeded"},
                              {"context", context}});
}
HttpResponse Application::HandleHttp(const HttpRequest& request) {
    auto& i = *impl_;
    try {
        const auto base = i.config.api_prefix;
        if (request.method == "GET" &&
            (request.target == base + "/healthz" || request.target == "/healthz"))
            return Reply(
                200, {{"status", "ok"},
                      {"partition_maintenance", i.partition_degraded.load() ? "degraded" : "ok"}});
        if (!i.initialized.load())
            return Error(503, "EINTERNAL");
        if (request.method == "GET" &&
            (request.target == base + "/readyz" || request.target == "/readyz"))
            return i.store.ProbeWritable() ? Reply(200, {{"status", "ready"}})
                                           : Error(503, "EINTERNAL");
        if (request.method == "POST" && request.target == base + "/auth/login") {
            if (!protocol::IsStrictJson(request.body))
                return Error(400, "EINVALID_REQUEST");
            auto p = Json::parse(request.body);
            if (!p.is_object() || p.size() != 2 || !p.at("username").is_string() ||
                !p.at("password").is_string())
                return Error(400, "EINVALID_REQUEST");
            bool rate_limited = false;
            auto token =
                i.auth.Login(p["username"], p["password"],
                             static_cast<std::int64_t>(i.config.session_ttl_seconds) * 1000,
                             request.remote_address, &rate_limited);
            if (rate_limited)
                return Error(429, "ERATE_LIMIT");
            return token ? Reply(200, {{"token", *token},
                                       {"token_type", "Bearer"},
                                       {"expires_in", i.config.session_ttl_seconds}})
                         : Error(401, "EUNAUTHORIZED");
        }
        auto session = i.auth.Authenticate(request.authorization);
        if (!session)
            return Error(401, "EUNAUTHORIZED");
        if (request.method == "POST" && request.target == base + "/auth/logout") {
            i.auth.Logout(request.authorization);
            i.store.Audit(session->user.id, "logout", "session", "{}");
            return Reply(200, {{"status", "logged_out"}});
        }
        if (request.method == "GET" && request.target == base + "/users/me")
            return Reply(200, {{"id", session->user.id},
                               {"username", session->user.username},
                               {"role", session->user.role}});
        if (request.method == "POST" && request.target == base + "/users/me/keys") {
            if (!protocol::IsStrictJson(request.body))
                return Error(400, "EINVALID_REQUEST");
            auto p = Json::parse(request.body);
            if (!p.is_object() || !p.at("public_key").is_string() || !p.at("key_id").is_string())
                return Error(400, "EINVALID_REQUEST");
            auto der = security::DecodeBase64(p["public_key"].get<std::string>());
            if (!der)
                return Error(400, "EINVALID_REQUEST");
            auto key = security::P256KeyId(der.value());
            if (!key || key.value() != p["key_id"].get<std::string>())
                return Error(400, "EINVALID_REQUEST");
            i.store.PutUserKey(session->user.id, key.value(), p["public_key"],
                               p.value("attestation", Json::array()).dump());
            return Reply(201, {{"key_id", key.value()}, {"trusted", false}});
        }
        if (request.method == "GET" && request.target == base + "/devices") {
            Json list = Json::array();
            for (const auto& d : i.store.ListDevices())
                if (i.Allowed(session->user, d.device_id, "view")) {
                    auto view = DeviceJson(d);
                    view["status"] = i.EffectiveStatus(d);
                    list.push_back(std::move(view));
                }
            return Reply(200, {{"devices", list}});
        }
        const std::string device_prefix = base + "/devices/", command_prefix = base + "/commands/";
        if (request.target.rfind(device_prefix, 0) == 0) {
            const auto rest = request.target.substr(device_prefix.size());
            const auto slash = rest.find('/');
            if (slash == std::string::npos)
                return Error(404, "ENOT_FOUND");
            const auto device = rest.substr(0, slash), endpoint = rest.substr(slash + 1);
            if (endpoint == "status" && request.method == "GET") {
                if (!i.Allowed(session->user, device, "view"))
                    return Error(403, "EPERMISSION");
                auto d = i.store.FindDevice(device);
                if (!d)
                    return Error(404, "ENOT_FOUND");
                return Reply(200, {{"device_id", device},
                                   {"status", i.EffectiveStatus(*d)},
                                   {"data", Json::parse(d->state_json)},
                                   {"last_seen_ms", d->last_seen_ms}});
            }
            if (endpoint == "commands" && request.method == "POST")
                return i.Submit(session->user, request.body, device);
        }
        if (request.method == "GET" && request.target.rfind(command_prefix, 0) == 0) {
            const auto command_id = request.target.substr(command_prefix.size());
            if (!IsCommandUuidV7(command_id))
                return Error(400, "EINVALID_REQUEST");
            auto command = i.store.FindCommand(command_id);
            if (!command) {
                std::lock_guard<std::mutex> guard(i.mutex);
                auto pending = i.emergencies.find(request.target.substr(command_prefix.size()));
                if (pending != i.emergencies.end())
                    command = pending->second.record;
            }
            if (!command)
                return Error(404, "ENOT_FOUND");
            if (!i.Allowed(session->user, command->device_id, "view"))
                return Error(403, "EPERMISSION");
            return Reply(200, CommandService::State(*command));
        }
        return Error(404, "ENOT_FOUND");
    } catch (const Json::exception&) {
        return Error(400, "EINVALID_REQUEST");
    } catch (const std::invalid_argument&) {
        return Error(400, "EINVALID_REQUEST");
    } catch (const std::exception&) {
        return Error(503, "EINTERNAL");
    }
}
void Application::DeviceOpen(ConnectionId id, WsCallbacks callbacks) {
    if (!impl_->initialized.load()) {
        if (callbacks.close)
            callbacks.close(1013, "service initialization pending");
        return;
    }
    Impl::DeviceConnection c;
    c.source = RandomUuidV4();
    std::lock_guard<std::mutex> guard(impl_->mutex);
    c.callbacks = std::move(callbacks);
    impl_->devices.emplace(id, std::move(c));
}
void Application::DeviceMessage(ConnectionId id, const std::string& text) {
    auto& i = *impl_;
    std::string device;
    if (DeviceHeartbeat(id, text))
        return;
    try {
        auto envelope = ParseEnvelope(text);
        const std::string type = envelope["type"];
        const auto& p = envelope["payload"];
        Impl::DeviceConnection current;
        {
            std::lock_guard<std::mutex> guard(i.mutex);
            auto it = i.devices.find(id);
            if (it == i.devices.end())
                return;
            current = it->second;
        }
        device = current.device_id;
        if (!current.authenticated) {
            if (type == "hello" && device.empty()) {
                auto admission = i.auth.AdmitHello();
                if (!admission) {
                    // No DB/audit writes for rejected floods; never trust forwarded IP headers.
                    i.CloseDevice(id, 1013, "authentication rate limit");
                    return;
                }
                if (p.size() != 2 || !p.at("device_id").is_string() ||
                    !p.at("protocol_version").is_string() || p["protocol_version"] != "1.0") {
                    i.FailAuth(id, device, "invalid_hello");
                    return;
                }
                device = p["device_id"];
                if (device.empty() || device.size() > 50 ||
                    device.find('\0') != std::string::npos) {
                    i.FailAuth(id, "invalid-device-id", "invalid_device_id");
                    return;
                }
                auto registered = i.store.FindDevice(device);
                if (!registered || !i.store.GetDeviceKey(device)) {
                    i.FailAuth(id, device, "unknown_device_key");
                    return;
                }
                if (registered->environment != i.config.environment) {
                    i.AuditFailure(device, "environment_mismatch");
                    i.CloseDevice(id, 4003, "environment mismatch");
                    return;
                }
                if (sodium_init() < 0)
                    throw std::runtime_error("crypto initialization failed");
                std::vector<std::uint8_t> raw(32);
                randombytes_buf(raw.data(), raw.size());
                auto nonce = security::EncodeBase64(raw), ts = Timestamp(WallTimeMs());
                {
                    std::lock_guard<std::mutex> guard(i.mutex);
                    auto it = i.devices.find(id);
                    if (it == i.devices.end())
                        return;
                    it->second.device_id = device;
                    it->second.nonce = nonce;
                    it->second.challenge_ts = ts;
                    it->second.challenge_deadline = MonotonicTimeMs() + i.config.challenge_ttl_ms;
                }
                if (current.callbacks.send)
                    current.callbacks.send(Envelope("challenge", {{"nonce", nonce}, {"ts", ts}}),
                                           true);
                return;
            }
            if (type != "auth" || device.empty()) {
                i.FailAuth(id, device, "unexpected_auth_message");
                return;
            }
            bool expired = false;
            {
                std::lock_guard<std::mutex> guard(i.mutex);
                auto it = i.devices.find(id);
                if (it == i.devices.end())
                    return;
                expired = it->second.consumed || MonotonicTimeMs() > it->second.challenge_deadline;
                it->second.consumed = true;
            }
            if (expired) {
                i.FailAuth(id, device, "expired_or_consumed_nonce");
                return;
            }
            if (p.size() != 4 || !p.at("device_id").is_string() || p["device_id"] != device ||
                !p.at("nonce").is_string() || p["nonce"] != current.nonce ||
                !p.at("ts").is_string() || p["ts"] != current.challenge_ts ||
                !p.at("sig").is_string()) {
                i.FailAuth(id, device, "challenge_mismatch");
                return;
            }
            auto key = i.store.GetDeviceKey(device);
            auto nonce = security::DecodeBase64(current.nonce),
                 sig = security::DecodeBase64(p["sig"].get<std::string>());
            auto rawkey = key ? security::DecodeBase64(*key)
                              : Result<std::vector<std::uint8_t>>::Err(ErrorCode::EUnauthorized);
            if (!nonce || !sig || !rawkey) {
                i.FailAuth(id, device, "invalid_key_or_signature_encoding");
                return;
            }
            auto input = security::AuthenticationInput(device, nonce.value(), current.challenge_ts);
            if (!input || !security::VerifyEd25519(rawkey.value(), input.value(), sig.value())) {
                i.FailAuth(id, device, "signature_mismatch");
                return;
            }
            if (MonotonicTimeMs() > current.challenge_deadline) {
                i.FailAuth(id, device, "expired_nonce_after_verification");
                return;
            }
            WsCallbacks replaced;
            auto lifecycle = i.DeviceLock(device);
            {
                std::unique_lock<std::mutex> lifecycle_guard(*lifecycle);
                if (MonotonicTimeMs() > current.challenge_deadline) {
                    lifecycle_guard.unlock();
                    i.FailAuth(id, device, "expired_nonce_before_publication");
                    return;
                }
                {
                    std::lock_guard<std::mutex> guard(i.mutex);
                    auto it = i.devices.find(id);
                    if (it == i.devices.end())
                        return;
                    auto old = i.online.find(device);
                    if (old != i.online.end() && old->second != id) {
                        auto oi = i.devices.find(old->second);
                        if (oi != i.devices.end()) {
                            replaced = oi->second.callbacks;
                            oi->second.authenticated = false;
                        }
                    }
                    i.online[device] = id;
                    i.pending_offline.erase(device);
                    it->second.authenticated = true;
                    it->second.last_hb = MonotonicTimeMs();
                    it->second.next_hb = it->second.last_hb + i.config.heartbeat_interval_ms;
                }
                auto d = i.store.FindDevice(device);
                if (d)
                    i.store.SetDeviceState(device, "online", WallTimeMs(), d->state_json,
                                           d->capabilities_json);
            }
            if (replaced.close)
                replaced.close(4001, "connection replaced");
            i.store.Audit(std::nullopt, "device_authenticated", device, "{}");
            if (current.callbacks.send)
                current.callbacks.send(Envelope("auth_ok", {{"session_id", RandomUuidV4()}}), true);
            for (const auto& command : i.store.PendingCommands(device, WallTimeMs()))
                i.Dispatch(command);
            return;
        }
        {
            std::lock_guard<std::mutex> guard(i.mutex);
            auto online = i.online.find(device);
            if (online == i.online.end() || online->second != id)
                return;
        }
        if (type == "heartbeat") {
            if (!ValidHeartbeat(p)) {
                i.CloseDevice(id, 1008, "invalid heartbeat");
                return;
            }
            {
                std::lock_guard<std::mutex> guard(i.mutex);
                auto it = i.devices.find(id);
                if (it != i.devices.end() && it->second.authenticated)
                    it->second.last_hb = MonotonicTimeMs();
            }
            return;
        }
        if (type == "status") {
            auto lifecycle = i.DeviceLock(device);
            {
                std::lock_guard<std::mutex> lifecycle_guard(*lifecycle);
                {
                    std::lock_guard<std::mutex> guard(i.mutex);
                    auto it = i.online.find(device);
                    if (it == i.online.end() || it->second != id)
                        return;
                }
                auto d = i.store.FindDevice(device);
                if (d)
                    i.store.SetDeviceState(device, "online", WallTimeMs(), p.dump(),
                                           p.value("capabilities", Json::object()).dump());
            }
            i.Push(device, "data",
                   {{"topic", "device/" + device + "/status"}, {"device_id", device}, {"data", p}});
            return;
        }
        if (type == "ack" || type == "result") {
            if (!p.at("command_id").is_string())
                throw std::invalid_argument("invalid command id");
            if (type == "ack" && !p.at("accepted").is_boolean())
                throw std::invalid_argument("invalid ACK");
            if (type == "result" && !ValidDeviceResult(p))
                throw std::invalid_argument("invalid RESULT");
            i.ApplyDeviceEvent(id, device, type, p);
            return;
        }

        if (type == "auth") {
            i.AuditFailure(device, "replayed_auth");
            i.CloseDevice(id, 4001, "replayed authentication");
            DeviceClose(id);
            return;
        }
        if (type == "error") {
            i.store.Audit(std::nullopt, "device_error", device, p.dump());
            return;
        }
        i.CloseDevice(id, 1008, "unsupported message");
    } catch (const Json::exception&) {
        i.AuditFailure(device, "malformed_message");
        i.CloseDevice(id, 1008, "invalid message");
        DeviceClose(id);
    } catch (const std::invalid_argument&) {
        i.AuditFailure(device, "malformed_message");
        i.CloseDevice(id, 1008, "invalid message");
        DeviceClose(id);
    } catch (const std::exception&) {
        i.CloseDevice(id, 1011, "service unavailable");
    }
}
void Application::DeviceClose(ConnectionId id) {
    auto& i = *impl_;
    std::string device;
    bool was_online = false;
    {
        std::lock_guard<std::mutex> guard(i.mutex);
        auto it = i.devices.find(id);
        if (it == i.devices.end())
            return;
        device = it->second.device_id;
        auto online = i.online.find(device);
        if (online != i.online.end() && online->second == id) {
            i.online.erase(online);
            i.pending_offline[device] = id;
            was_online = true;
        }
        i.devices.erase(it);
    }
    if (!was_online)
        return;
    try {
        i.PersistOffline(device);
    } catch (const std::exception&) { /* Tick retries without changing sample or seen timestamps. */
    }
}
HttpResponse Application::FrontendOpen(ConnectionId id, const std::string& authorization,
                                       WsCallbacks callbacks) {
    auto& i = *impl_;
    try {
        if (!i.initialized.load())
            return Error(503, "EINTERNAL");
        if (!i.auth.Authenticate(authorization))
            return Error(401, "EUNAUTHORIZED");
        std::lock_guard<std::mutex> guard(i.mutex);
        i.frontends.emplace(id, Impl::FrontendConnection{std::move(callbacks), authorization, {}});
        return Reply(200, Json::object());
    } catch (const std::exception&) {
        return Error(503, "EINTERNAL");
    }
}
void Application::FrontendMessage(ConnectionId id, const std::string& text) {
    auto& i = *impl_;
    Impl::FrontendConnection peer;
    {
        std::lock_guard<std::mutex> guard(i.mutex);
        auto it = i.frontends.find(id);
        if (it == i.frontends.end())
            return;
        peer = it->second;
    }
    try {
        auto session = i.auth.Authenticate(peer.authorization);
        if (!session) {
            if (peer.callbacks.close)
                peer.callbacks.close(4001, "session expired or revoked");
            return;
        }
        auto envelope = ParseEnvelope(text);
        const std::string type = envelope["type"];
        const auto& p = envelope["payload"];
        if (type == "subscribe" || type == "unsubscribe") {
            auto device = SubscriptionDevice(p);
            if (device.empty())
                throw std::invalid_argument("invalid topic");
            auto record = i.store.FindDevice(device);
            if (record && record->environment != i.config.environment) {
                if (peer.callbacks.close)
                    peer.callbacks.close(4003, "environment mismatch");
                return;
            }
            if (!i.Allowed(session->user, device, "view")) {
                if (peer.callbacks.close)
                    peer.callbacks.close(4002, "device access denied");
                return;
            }
            {
                std::lock_guard<std::mutex> guard(i.mutex);
                auto it = i.frontends.find(id);
                if (it == i.frontends.end())
                    return;
                if (type == "subscribe")
                    it->second.subscriptions.insert(device);
                else
                    it->second.subscriptions.erase(device);
            }
            if (peer.callbacks.send)
                peer.callbacks.send(
                    Envelope(type == "subscribe" ? "subscribed" : "unsubscribed",
                             {{"topic", "device/" + device + "/status"}, {"device_id", device}}),
                    false);
        } else if (type == "command" || type == "estop") {
            if (!p.at("device_id").is_string())
                throw std::invalid_argument("missing device");
            auto device = i.store.FindDevice(p["device_id"]);
            if (device && device->environment != i.config.environment) {
                if (peer.callbacks.close)
                    peer.callbacks.close(4003, "environment mismatch");
                return;
            }
            auto response = i.Submit(session->user, text, p["device_id"]);
            if (response.status == 403) {
                if (peer.callbacks.close)
                    peer.callbacks.close(4002, "device access denied");
                return;
            }
            if (peer.callbacks.send)
                peer.callbacks.send(
                    Envelope(
                        response.status < 300 ? "command_state" : "error",
                        Json::parse(response.body).at(response.status < 300 ? "data" : "error")),
                    type == "estop");
        } else if (type == "heartbeat" && ValidHeartbeat(p)) {
            if (peer.callbacks.send)
                peer.callbacks.send(Envelope("heartbeat", p), false);
        } else
            throw std::invalid_argument("unsupported message");
    } catch (const Json::exception&) {
        if (peer.callbacks.close)
            peer.callbacks.close(1008, "invalid message");
    } catch (const std::invalid_argument&) {
        if (peer.callbacks.close)
            peer.callbacks.close(1008, "invalid message");
    } catch (const std::exception&) {
        if (peer.callbacks.close)
            peer.callbacks.close(1011, "service unavailable");
    }
}
void Application::FrontendClose(ConnectionId id) {
    std::lock_guard<std::mutex> guard(impl_->mutex);
    impl_->frontends.erase(id);
}
void Application::HeartbeatTick() {
    auto& i = *impl_;
    const auto now = MonotonicTimeMs();
    struct Work {
        ConnectionId id;
        WsCallbacks callbacks;
        bool expired;
        std::uint32_t sequence;
    };
    std::vector<Work> work;
    {
        std::lock_guard<std::mutex> guard(i.mutex);
        for (auto& [id, c] : i.devices) {
            if (!c.authenticated) {
                if (now - c.opened > i.config.auth_timeout_ms)
                    work.push_back({id, c.callbacks, true, 0});
            } else if (now - c.last_hb > i.config.heartbeat_timeout_ms)
                work.push_back({id, c.callbacks, true, 0});
            else if (now >= c.next_hb) {
                c.next_hb = now + i.config.heartbeat_interval_ms;
                work.push_back({id, c.callbacks, false, ++c.hb_sequence});
            }
        }
    }
    for (const auto& w : work) {
        if (w.expired) {
            if (w.callbacks.close)
                w.callbacks.close(4001, "heartbeat/authentication timeout");
        } else if (w.callbacks.send)
            w.callbacks.send(Envelope("heartbeat", {{"sequence", w.sequence}}), true);
    }
    // Transport Close posts DeviceClose to a worker; no DB runs on this path.
}
bool Application::DeviceHeartbeat(ConnectionId id, const std::string& text) {
    try {
        auto e = ParseEnvelope(text);
        if (e["type"] != "heartbeat")
            return false;
        WsCallbacks callbacks;
        const bool valid = ValidHeartbeat(e["payload"]);
        {
            std::lock_guard<std::mutex> guard(impl_->mutex);
            auto it = impl_->devices.find(id);
            if (it == impl_->devices.end() || !it->second.authenticated)
                return false;
            auto generation = impl_->online.find(it->second.device_id);
            if (generation == impl_->online.end() || generation->second != id)
                return false;
            if (valid)
                it->second.last_hb = MonotonicTimeMs();
            callbacks = it->second.callbacks;
        }
        if (!valid && callbacks.close)
            callbacks.close(1008, "invalid heartbeat");
        return true;
    } catch (const std::exception&) {
        return false;
    }
}
void Application::Tick() {
    auto& i = *impl_;
    const auto now = MonotonicTimeMs();
    if (!i.initialized.load()) {
        try {
            i.store.Migrate(i.config.migrations_path);
            i.store.ResetOnlineDevices();
            i.initialized = true;
        } catch (const std::exception&) {
            return;
        }
    }
    if (now >= i.next_partitions) {
        i.next_partitions = now + i.config.partition_maintenance_interval_ms;
        try {
            i.store.EnsurePartitions(WallTimeMs(), i.config.partition_months_ahead);
            i.partition_degraded = false;
        } catch (const std::exception&) {
            i.partition_degraded = true;
        }
    }
    std::vector<std::pair<ConnectionId, Impl::FrontendConnection>> frontends;
    std::vector<std::string> offline_retries;
    std::vector<ConnectionId> expired_devices;
    std::vector<std::string> expired_auth;
    {
        std::lock_guard<std::mutex> guard(i.mutex);
        for (const auto& f : i.frontends) frontends.push_back(f);
        for (const auto& [device, generation] : i.pending_offline) {
            (void)generation;
            offline_retries.push_back(device);
        }
        for (const auto& [id, c] : i.devices)
            if ((!c.authenticated && now - c.opened > i.config.auth_timeout_ms) ||
                (c.authenticated && now - c.last_hb > i.config.heartbeat_timeout_ms))
                expired_devices.push_back(id);
        for (const auto id : expired_devices) {
            const auto& c = i.devices.at(id);
            if (!c.authenticated)
                expired_auth.push_back(c.device_id);
        }
    }
    for (const auto& device : offline_retries) {
        try {
            i.PersistOffline(device);
        } catch (const std::exception&) {
        }
    }
    for (const auto& device : expired_auth) {
        try {
            i.AuditFailure(device, "authentication_timeout");
        } catch (const std::exception&) {
        }
    }
    for (const auto id : expired_devices) DeviceClose(id);
    // DB work follows all heartbeat scheduling and never holds registry mutex.
    for (const auto& [id, peer] : frontends) {
        (void)id;
        try {
            auto session = i.auth.Authenticate(peer.authorization);
            if (!session) {
                if (peer.callbacks.close)
                    peer.callbacks.close(4001, "session expired or revoked");
                continue;
            }
            for (const auto& device : peer.subscriptions)
                if (!i.Allowed(session->user, device, "view")) {
                    if (peer.callbacks.close)
                        peer.callbacks.close(4002, "device access denied");
                    break;
                }
        } catch (const std::exception&) {
            if (peer.callbacks.close)
                peer.callbacks.close(1011, "service unavailable");
        }
    }
    {
        std::vector<std::string> retry_emergencies;
        {
            std::lock_guard<std::mutex> guard(i.mutex);
            for (auto it = i.emergencies.begin(); it != i.emergencies.end();) {
                if (it->second.persisted)
                    it = i.emergencies.erase(it);
                else {
                    retry_emergencies.push_back(it->first);
                    ++it;
                }
            }
        }
        for (const auto& id : retry_emergencies) {
            try {
                i.PersistEmergency(id);
            } catch (const std::exception&) {
            }
        }
    }
    if (now >= i.next_scan) {
        i.next_scan = now + 1000;
        try {
            for (const auto& expired : i.store.ExpireCommands(WallTimeMs())) {
                i.PushState(expired);
                std::lock_guard<std::mutex> guard(i.mutex);
                for (auto& [id, peer] : i.devices) {
                    (void)id;
                    peer.attempts.erase(expired.command_id);
                }
            }
        } catch (const std::exception&) { /* readyz reports failure, next tick retries. */
        }
    }
}
}  // namespace km3::server
