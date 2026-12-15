#include "km3/security.hpp"
#include "km3/server/application.hpp"
#include "km3/server/auth.hpp"
#include "km3/server/command_service.hpp"
#include "km3/server/device_service.hpp"
#include "test_harness.hpp"
#include <atomic>
#include <cstdlib>
#include <filesystem>
#include <functional>
#include <iostream>
#include <memory>
#include <mutex>
#include <openssl/evp.h>
#include <openssl/ec.h>
#include <openssl/x509.h>
#include <sodium.h>
#include <sstream>
#include <thread>
#include <unistd.h>
using namespace km3::server;
using Json = nlohmann::json;
namespace {
std::unique_ptr<Store> store;
std::unique_ptr<Application> app;
Config config;
UserRecord admin, viewer, operator_user;
std::string admin_auth, viewer_auth, operator_auth;
std::vector<std::uint8_t> device_public, device_secret;
int command_number = 0;
struct Peer {
    std::vector<std::string> sent;
    std::vector<int> closed;
    std::function<void(const std::string&)> on_send;
    std::mutex mutex;
    WsCallbacks Callbacks() {
        return {[this](std::string text, bool) {
                    {
                        std::lock_guard<std::mutex> guard(mutex);
                        sent.push_back(text);
                    }
                    if (on_send)
                        on_send(text);
                    return true;
                },
                [this](std::uint16_t code, std::string) {
                    std::lock_guard<std::mutex> guard(mutex);
                    closed.push_back(code);
                }};
    }
    Json Last(const std::string& type) {
        std::lock_guard<std::mutex> guard(mutex);
        for (auto it = sent.rbegin(); it != sent.rend(); ++it) {
            auto envelope = ParseEnvelope(*it);
            if (envelope["type"] == type)
                return envelope["payload"];
        }
        return Json();
    }
    int ClosedCode() {
        std::lock_guard<std::mutex> guard(mutex);
        return closed.empty() ? 0 : closed.back();
    }
    int CountType(const std::string& type) {
        std::lock_guard<std::mutex> guard(mutex);
        int count = 0;
        for (const auto& text : sent)
            if (ParseEnvelope(text)["type"] == type)
                ++count;
        return count;
    }
};
std::string Env(const char* name, const std::string& fallback) {
    auto value = std::getenv(name);
    return value ? value : fallback;
}
Json Query(const std::string& sql) {
    auto lease = store->Pool().Acquire();
    pqxx::work tx(lease.Connection());
    auto rows = tx.exec(sql);
    Json out = Json::array();
    for (auto row : rows) {
        Json values = Json::array();
        for (auto field : row) values.push_back(field.is_null() ? Json() : Json(field.c_str()));
        out.push_back(values);
    }
    tx.commit();
    return out;
}
std::string Login(const std::string& name,
                  const std::string& password = "offline-fixture-password") {
    auto response =
        app->HandleHttp({"POST", "/api/v1/auth/login", "",
                         Json{{"username", name}, {"password", password}}.dump(), "127.0.0.1"});
    if (response.status != 200)
        return {};
    return "Bearer " + Json::parse(response.body).at("data").at("token").get<std::string>();
}
void Register(const std::string& id, const std::string& environment = "test", bool key = true) {
    DeviceRecord d;
    d.device_id = id;
    d.name = id;
    d.model = "offline-mock";
    d.environment = environment;
    store->UpsertDevice(d);
    if (key)
        store->PutDeviceKey(id, TokenHash(id), km3::security::EncodeBase64(device_public));
}
void Hello(ConnectionId id, Peer& peer, const std::string& device) {
    app->DeviceOpen(id, peer.Callbacks());
    app->DeviceMessage(id, Envelope("hello", {{"device_id", device}, {"protocol_version", "1.0"}}));
}
std::string AuthEnvelope(Peer& peer, const std::string& device, const std::string& mode = "good") {
    auto challenge = peer.Last("challenge");
    auto raw = km3::security::DecodeBase64(challenge.at("nonce").get<std::string>());
    auto input = km3::security::AuthenticationInput(device, raw.value(),
                                                    challenge.at("ts").get<std::string>());
    auto signature = km3::security::SignEd25519(device_secret, input.value());
    if (mode == "bad_sig")
        signature.value()[0] ^= 1;
    return Envelope("auth", {{"device_id", device},
                             {"nonce", challenge.at("nonce")},
                             {"ts", challenge.at("ts")},
                             {"sig", km3::security::EncodeBase64(signature.value())}});
}
void Authenticate(ConnectionId id, Peer& peer, const std::string& device) {
    Hello(id, peer, device);
    app->DeviceMessage(id, AuthEnvelope(peer, device));
}
std::string Command(const std::string& device, int priority = 3, int timeout = 60000,
                    std::int64_t timestamp = WallTimeMs()) {
    ++command_number;
    char tail[13];
    std::snprintf(tail, sizeof(tail), "%012d", command_number);
    km3::protocol::SignedCommand c;
    c.message_id = RandomUuidV4();
    c.message_ts = Timestamp(WallTimeMs());
    c.estop = priority == 1;
    auto original_timestamp = Timestamp(timestamp + 8 * 60 * 60 * 1000);
    original_timestamp.replace(original_timestamp.size() - 1, 1, "456+08:00");
    c.command = {device,
                 std::string("019c0000-0000-7000-8000-") + tail,
                 priority == 1 ? "estop" : "climb.set_velocity",
                 {{"speed_mps", "0.2500"}, {"target_id", "mock.climb"}},
                 static_cast<std::uint32_t>(priority),
                 static_cast<std::uint32_t>(timeout),
                 original_timestamp,
                 "18446744073709551615",
                 std::string(64, 'a')};
    c.sig = "AQID";  // Structural fixture only; real device is the P-256 authority.
    auto wire = km3::protocol::EncodeCommandEnvelope(c);
    if (!wire)
        throw std::runtime_error("invalid fixture command");
    return " \n" + wire.value() + " \n";
}
HttpResponse Submit(const std::string& wire, const std::string& auth = admin_auth) {
    auto c = km3::protocol::ParseCommandEnvelope(wire);
    return app->HandleHttp({"POST", "/api/v1/devices/" + c.value().command.device_id + "/commands",
                            auth, wire, "127.0.0.1"});
}
std::string Id(const std::string& wire) {
    return km3::protocol::ParseCommandEnvelope(wire).value().command.command_id;
}
std::string SignedFixture(const std::string& device, const std::string& type,
                          std::map<std::string, std::string> params,
                          std::vector<std::uint8_t>* public_key = nullptr) {
    auto c = km3::protocol::ParseCommandEnvelope(Command(device)).value();
    c.command.command_type = type;
    c.command.params = std::move(params);
    using KeyCtx = std::unique_ptr<EVP_PKEY_CTX, decltype(&EVP_PKEY_CTX_free)>;
    using Key = std::unique_ptr<EVP_PKEY, decltype(&EVP_PKEY_free)>;
    using MdCtx = std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)>;
    KeyCtx key_ctx(EVP_PKEY_CTX_new_id(EVP_PKEY_EC, nullptr), EVP_PKEY_CTX_free);
    EVP_PKEY* raw_key = nullptr;
    if (!key_ctx || EVP_PKEY_keygen_init(key_ctx.get()) != 1 ||
        EVP_PKEY_CTX_set_ec_paramgen_curve_nid(key_ctx.get(), NID_X9_62_prime256v1) != 1 ||
        EVP_PKEY_keygen(key_ctx.get(), &raw_key) != 1)
        throw std::runtime_error("fixture key generation failed");
    Key key(raw_key, EVP_PKEY_free);
    const int spki_size = i2d_PUBKEY(key.get(), nullptr);
    if (spki_size <= 0) throw std::runtime_error("fixture SPKI failed");
    std::vector<std::uint8_t> spki(spki_size);
    auto* cursor = spki.data();
    if (i2d_PUBKEY(key.get(), &cursor) != spki_size)
        throw std::runtime_error("fixture SPKI encoding failed");
    c.command.key_id = km3::security::P256KeyId(spki).value();
    auto canonical = km3::security::CanonicalizeCommand(c.command).value();
    MdCtx md(EVP_MD_CTX_new(), EVP_MD_CTX_free);
    std::size_t size = 0;
    if (!md || EVP_DigestSignInit(md.get(), nullptr, EVP_sha256(), nullptr, key.get()) != 1 ||
        EVP_DigestSign(md.get(), nullptr, &size,
                       reinterpret_cast<const unsigned char*>(canonical.data()), canonical.size()) != 1)
        throw std::runtime_error("fixture signing failed");
    std::vector<std::uint8_t> sig(size);
    if (EVP_DigestSign(md.get(), sig.data(), &size,
                       reinterpret_cast<const unsigned char*>(canonical.data()), canonical.size()) != 1)
        throw std::runtime_error("fixture signing failed");
    sig.resize(size);
    c.sig = km3::security::EncodeBase64(sig);
    if (!km3::security::VerifyCommand(c.command, c.sig, {{c.command.key_id, spki}}))
        throw std::runtime_error("fixture signature verification failed");
    if (public_key) *public_key = spki;
    return km3::protocol::EncodeCommandEnvelope(c).value();
}
std::string SignedClear(const std::string& device) {
    return SignedFixture(device, "estop.clear", {});
}
}  // namespace
KM3_TEST(ClearIsRejectedAtRestAndWebSocketWithoutSideEffects) {
    for (bool online : {false, true}) {
        const std::string device = online ? "clear-online" : "clear-offline";
        Register(device);
        Peer device_peer, frontend;
        if (online) Authenticate(901, device_peer, device);
        KM3_CHECK_EQ(store->FindDevice(device)->status, online ? "online" : "offline");
        const auto commands_before = Query("SELECT count(*) FROM device_commands")[0][0];
        const auto attempts_before = Query("SELECT count(*) FROM command_attempts")[0][0];
        auto rest_wire = SignedClear(device);
        auto response = Submit(rest_wire);
        KM3_CHECK_EQ(response.status, 422u);
        auto error = Json::parse(response.body)["error"];
        KM3_CHECK_EQ(error["code"], "ECOMMAND_REJECTED");
        KM3_CHECK_EQ(error["message"], "解除急停锁存仅允许通过路径 A 直连设备");
        KM3_CHECK(!store->FindCommand(Id(rest_wire)));
        KM3_CHECK_EQ(app->FrontendOpen(online ? 903 : 902, admin_auth, frontend.Callbacks()).status, 200u);
        auto ws_wire = SignedClear(device);
        app->FrontendMessage(online ? 903 : 902, ws_wire);
        KM3_CHECK_EQ(frontend.Last("error")["code"], "ECOMMAND_REJECTED");
        KM3_CHECK_EQ(frontend.Last("error")["message"], "解除急停锁存仅允许通过路径 A 直连设备");
        KM3_CHECK_EQ(frontend.ClosedCode(), 0);
        KM3_CHECK(!store->FindCommand(Id(ws_wire)));
        KM3_CHECK_EQ(Query("SELECT count(*) FROM device_commands")[0][0], commands_before);
        KM3_CHECK_EQ(Query("SELECT count(*) FROM command_attempts")[0][0], attempts_before);
        KM3_CHECK(store->PendingCommands(device, WallTimeMs()).empty());
        KM3_CHECK_EQ(device_peer.CountType("command"), 0);
        const auto tunnel = Envelope("tunnel_data", {{"tunnel_id", "fixture"},
            {"payload_b64", km3::security::EncodeBase64(std::vector<std::uint8_t>(ws_wire.begin(), ws_wire.end()))}});
        KM3_CHECK_EQ(app->HandleHttp({"POST", "/api/v1/devices/" + device + "/commands",
                                      admin_auth, tunnel, "127.0.0.1"}).status, 400u);
        app->FrontendMessage(online ? 903 : 902, tunnel);
        KM3_CHECK_EQ(frontend.ClosedCode(), 1008);
        KM3_CHECK_EQ(Query("SELECT count(*) FROM device_commands")[0][0], commands_before);
        KM3_CHECK_EQ(Query("SELECT count(*) FROM command_attempts")[0][0], attempts_before);
        KM3_CHECK_EQ(device_peer.CountType("command"), 0);
        app->FrontendClose(online ? 903 : 902);
        if (online) app->DeviceClose(901);
    }
}
KM3_TEST(PasswordWrongRevocationAndScope) {
    KM3_CHECK(Login("fixture-admin", "wrong").empty());
    KM3_CHECK_EQ(app->HandleHttp({"GET", "/api/v1/devices", "", "", ""}).status, 401u);
    Register("scope-device");
    KM3_CHECK_EQ(
        app->HandleHttp({"GET", "/api/v1/devices/scope-device/status", viewer_auth, "", ""}).status,
        403u);
    store->GrantDeviceAccess(viewer.id, "scope-device", "view");
    KM3_CHECK_EQ(
        app->HandleHttp({"GET", "/api/v1/devices/scope-device/status", viewer_auth, "", ""}).status,
        200u);
    KM3_CHECK_EQ(Submit(Command("scope-device"), viewer_auth).status, 403u);
    Peer peer;
    KM3_CHECK_EQ(app->FrontendOpen(1, viewer_auth, peer.Callbacks()).status, 200u);
    app->FrontendMessage(1, Envelope("subscribe", {{"device_id", "scope-device"}}));
    KM3_CHECK_EQ(peer.CountType("subscribed"), 1);
    KM3_CHECK_EQ(app->HandleHttp({"POST", "/api/v1/auth/logout", viewer_auth, "", ""}).status,
                 200u);
    app->HeartbeatTick();
    app->Tick();
    KM3_CHECK(!peer.closed.empty());
    KM3_CHECK_EQ(peer.ClosedCode(), 4001);
    KM3_CHECK_EQ(app->HandleHttp({"GET", "/api/v1/devices", viewer_auth, "", ""}).status, 401u);
    app->FrontendClose(1);
    viewer_auth = Login("fixture-viewer");
    auto expired_token = RandomToken();
    store->CreateSession(TokenHash(expired_token), viewer.id, WallTimeMs() + 20);
    Peer expiring;
    KM3_CHECK_EQ(app->FrontendOpen(2, "Bearer " + expired_token, expiring.Callbacks()).status,
                 200u);
    std::this_thread::sleep_for(std::chrono::milliseconds(25));
    app->HeartbeatTick();
    app->Tick();
    KM3_CHECK_EQ(expiring.ClosedCode(), 4001);
    app->FrontendClose(2);
    store->GrantDeviceAccess(operator_user.id, "scope-device", "view");
    store->GrantDeviceAccess(operator_user.id, "scope-device", "control");
    KM3_CHECK_EQ(Submit(Command("scope-device", 1), operator_auth).status, 403u);
}
KM3_TEST(DeviceAuthenticationNegativeAuditAndGeneration) {
    Register("auth-device");
    Register("unknown-key", "test", false);
    Register("foreign-device", "prod");
    Peer oversized;
    Hello(9, oversized, std::string(500, 'x'));
    KM3_CHECK_EQ(oversized.ClosedCode(), 4001);
    app->DeviceClose(9);
    KM3_CHECK_EQ(Query("SELECT count(*) FROM audit_logs WHERE action='device_auth_failed' "
                       "AND target='invalid-device-id'")[0][0],
                 "1");
    Peer unknown;
    Hello(10, unknown, "unknown-key");
    KM3_CHECK_EQ(unknown.ClosedCode(), 4001);
    app->DeviceClose(10);
    Peer bad;
    Hello(11, bad, "auth-device");
    app->DeviceMessage(11, AuthEnvelope(bad, "auth-device", "bad_sig"));
    KM3_CHECK_EQ(bad.ClosedCode(), 4001);
    KM3_CHECK_EQ(store->FindDevice("auth-device")->status, "offline");
    app->DeviceClose(11);
    Peer expired;
    Hello(12, expired, "auth-device");
    auto auth = AuthEnvelope(expired, "auth-device");
    std::this_thread::sleep_for(std::chrono::milliseconds(config.challenge_ttl_ms + 5));
    app->DeviceMessage(12, auth);
    KM3_CHECK_EQ(expired.ClosedCode(), 4001);
    app->DeviceClose(12);
    Peer delayed;
    Hello(17, delayed, "auth-device");
    auto delayed_auth = AuthEnvelope(delayed, "auth-device");
    auto key_lock = store->Pool().Acquire();
    pqxx::work locked_key(key_lock.Connection());
    locked_key.exec("LOCK TABLE device_public_keys IN ACCESS EXCLUSIVE MODE");
    std::thread authenticating([&] { app->DeviceMessage(17, delayed_auth); });
    std::this_thread::sleep_for(std::chrono::milliseconds(config.challenge_ttl_ms + 20));
    locked_key.commit();
    authenticating.join();
    KM3_CHECK_EQ(delayed.ClosedCode(), 4001);
    app->DeviceClose(17);
    Peer mismatch;
    Hello(13, mismatch, "auth-device");
    auto tampered = Json::parse(AuthEnvelope(mismatch, "auth-device"));
    tampered["payload"]["ts"] = "2026-11-06T00:00:00Z";
    app->DeviceMessage(13, tampered.dump());
    KM3_CHECK_EQ(mismatch.ClosedCode(), 4001);
    app->DeviceClose(13);
    Peer foreign;
    Hello(14, foreign, "foreign-device");
    KM3_CHECK_EQ(foreign.ClosedCode(), 4003);
    app->DeviceClose(14);
    Peer first, second;
    Authenticate(15, first, "auth-device");
    KM3_CHECK_EQ(store->FindDevice("auth-device")->status, "online");
    Authenticate(16, second, "auth-device");
    KM3_CHECK_EQ(first.ClosedCode(), 4001);
    app->DeviceClose(15);
    KM3_CHECK_EQ(store->FindDevice("auth-device")->status, "online");
    // The nonce is bound to the old connection; identical auth cannot authenticate the replacement.
    auto replay = AuthEnvelope(second, "auth-device");
    app->DeviceMessage(16, replay);
    KM3_CHECK_EQ(second.ClosedCode(), 4001);
    app->DeviceClose(16);
    KM3_CHECK(
        std::stoll(Query("SELECT count(*) FROM audit_logs WHERE action='device_auth_failed'")[0][0]
                       .get<std::string>()) >= 6);
}
KM3_TEST(QueueOfflineTimeoutOriginalBytesAndFailedUnknown) {
    Register("queue-device");
    auto p2 = Command("queue-device", 2);
    auto failed = Submit(p2);
    KM3_CHECK_EQ(failed.status, 202u);
    auto p2_record = store->FindCommand(Id(p2));
    KM3_REQUIRE(p2_record);
    KM3_CHECK_EQ(p2_record->error_code, "EDEVICE_OFFLINE");
    auto expired = Command("queue-device", 3, 1, WallTimeMs() - 1000);
    auto rejected = Submit(expired);
    KM3_CHECK_EQ(rejected.status, 202u);
    auto expired_record = store->FindCommand(Id(expired));
    KM3_REQUIRE(expired_record);
    KM3_CHECK_EQ(expired_record->status, "failed");
    KM3_CHECK_EQ(expired_record->error_code, "ECOMMAND_TIMEOUT");
    auto cross_device = Command("queue-device", 1);
    KM3_CHECK_EQ(app->HandleHttp({"POST", "/api/v1/devices/scope-device/commands", admin_auth,
                                  cross_device, "127.0.0.1"})
                     .status,
                 400u);
    auto wire = Command("queue-device");
    auto response = Submit(wire);
    KM3_CHECK_EQ(response.status, 202u);
    auto queued_record = store->FindCommand(Id(wire));
    KM3_REQUIRE(queued_record);
    KM3_CHECK_EQ(queued_record->status, "queued");
    KM3_CHECK_EQ(Submit(wire).status, 200u);
    auto conflict = Json::parse(wire);
    conflict["payload"]["params"]["speed_mps"] = "9";
    KM3_CHECK_EQ(Submit(conflict.dump()).status, 409u);
    Peer peer;
    Authenticate(20, peer, "queue-device");
    KM3_CHECK_EQ(peer.CountType("command"), 1);
    {
        std::lock_guard<std::mutex> guard(peer.mutex);
        bool exact = false;
        for (const auto& text : peer.sent)
            if (text == wire)
                exact = true;
        KM3_CHECK(exact);
    }
    auto wire_record = store->FindCommand(Id(wire));
    KM3_REQUIRE(wire_record);
    KM3_CHECK_EQ(wire_record->envelope, wire);
    app->DeviceMessage(20, Envelope("ack", {{"command_id", Id(wire)}, {"accepted", true}}));
    Json result = {{"command_id", Id(wire)},
                   {"success", false},
                   {"message", "outcome unavailable"},
                   {"data",
                    {{"execution_state", "unknown"},
                     {"completion_basis", "unconfirmed"},
                     {"source", "mock"},
                     {"raw", "kept"}}}};
    app->DeviceMessage(20, Envelope("result", result));
    auto saved = store->FindCommand(Id(wire));
    KM3_REQUIRE(saved);
    KM3_CHECK_EQ(saved->status, "failed");
    KM3_CHECK_EQ(Json::parse(saved->result_json), result);
    auto get = app->HandleHttp({"GET", "/api/v1/commands/" + Id(wire), admin_auth, "", ""});
    KM3_CHECK_EQ(Json::parse(get.body)["data"]["result"]["data"]["execution_state"], "unknown");
    auto status = Json{{"boot_id", "11111111-1111-4111-8111-111111111111"},
                       {"sample_seq", "18446744073709551615"},
                       {"targets", Json::array()},
                       {"valid_fields", Json::array()}};
    app->DeviceMessage(20, Envelope("status", status));
    KM3_CHECK_EQ(Json::parse(store->FindDevice("queue-device")->state_json), status);
    app->DeviceClose(20);
}
KM3_TEST(SignedRelayAndV2StatusSurviveServerTransport) {
    const std::string device = "v2-relay-device";
    Register(device);
    store->GrantDeviceAccess(viewer.id, device, "view");
    std::vector<std::uint8_t> public_key;
    const auto wire = " \n" + SignedFixture(device, "relay.set_channel",
                                    {{"target_id", "relay.main"}, {"channel", "3"}, {"enabled", "true"}},
                                    &public_key) + " \n";
    KM3_CHECK_EQ(Submit(wire, viewer_auth).status, 403u);
    KM3_CHECK_EQ(app->HandleHttp({"POST", "/api/v1/devices/scope-device/commands", admin_auth,
                                  wire, "127.0.0.1"}).status, 400u);
    auto unknown = Json::parse(wire);
    unknown["payload"]["command_type"] = "relay.unknown";
    KM3_CHECK_EQ(app->HandleHttp({"POST", "/api/v1/devices/" + device + "/commands", admin_auth,
                                  unknown.dump(), "127.0.0.1"}).status, 400u);
    KM3_CHECK(!store->FindCommand(Id(wire)));
    KM3_CHECK_EQ(Submit(wire).status, 202u);
    auto queued = store->FindCommand(Id(wire));
    KM3_REQUIRE(queued);
    KM3_CHECK_EQ(queued->status, "queued");
    KM3_CHECK_EQ(queued->envelope, wire);

    Peer first, second, frontend;
    Authenticate(801, first, device);
    app->DeviceClose(801);
    Authenticate(802, second, device);
    for (auto* peer : {&first, &second}) {
        std::lock_guard<std::mutex> guard(peer->mutex);
        bool verified = false;
        for (const auto& forwarded : peer->sent) {
            if (forwarded != wire) continue;
            const auto parsed = km3::protocol::ParseCommandEnvelope(forwarded);
            KM3_REQUIRE(parsed);
            verified = static_cast<bool>(km3::security::VerifyCommand(
                parsed.value().command, parsed.value().sig, {{parsed.value().command.key_id, public_key}}));
        }
        KM3_CHECK(verified);
    }
    KM3_CHECK_EQ(store->FindCommand(Id(wire))->attempts, 2);
    KM3_CHECK_EQ(app->FrontendOpen(803, viewer_auth, frontend.Callbacks()).status, 200u);
    app->FrontendMessage(803, Envelope("subscribe", {{"device_id", device}}));
    KM3_CHECK_EQ(frontend.CountType("subscribed"), 1);
    const Json status = {
        {"boot_id", "11111111-1111-4111-8111-111111111111"},
        {"sample_seq", "18446744073709551615"},
        {"targets", Json::array({
            {{"target_id", "pressure.main"}, {"sample_seq", "18446744073709551615"},
             {"timestamp_source", "TS_DEVICE"}, {"capture_uncertainty_us", 123},
             {"pressure_reference", "PRESSURE_GAUGE"},
             {"target", {{"position_counts", "-9223372036854775808"}}},
             {"measured", {{"pressure_pa", "12345.25"},
                           {"position_counts", "9223372036854775807"}}},
             {"valid_fields", {"target.position_counts", "measured.pressure_pa", "measured.position_counts"}}},
            {{"target_id", "future"}, {"timestamp_source", 99}, {"pressure_reference", 99}}
        })},
        {"capabilities", {{"targets", Json::array({
            {{"target_id", "relay.main"}, {"channels", {1, 3, 255}},
             {"position_units", {"mm", "deg"}}, {"deprecated_brush_channel", 3}}
        })}}}
    };
    app->DeviceMessage(802, Envelope("status", status));
    const auto record = store->FindDevice(device);
    KM3_REQUIRE(record);
    KM3_CHECK_EQ(Json::parse(record->state_json), status);
    KM3_CHECK_EQ(Json::parse(record->capabilities_json), status["capabilities"]);
    auto response = app->HandleHttp({"GET", "/api/v1/devices/" + device + "/status", viewer_auth, "", ""});
    KM3_CHECK_EQ(response.status, 200u);
    KM3_CHECK_EQ(Json::parse(response.body)["data"]["data"], status);
    KM3_CHECK_EQ(frontend.Last("data")["data"], status);
    app->FrontendClose(803);
    app->DeviceClose(802);
}
KM3_TEST(ReconnectReplayRejectionRemainsUnknownAndDoesNotExtendDeadline) {
    Register("reconnect-device");
    Peer first, second;
    Authenticate(30, first, "reconnect-device");
    auto wire = Command("reconnect-device", 3, 1000);
    Submit(wire);
    auto original = store->FindCommand(Id(wire));
    KM3_REQUIRE(original);
    const auto original_deadline = original->timeout_at_ms;
    app->DeviceClose(30);
    Authenticate(31, second, "reconnect-device");
    KM3_CHECK_EQ(second.CountType("command"), 1);
    auto resent = store->FindCommand(Id(wire));
    KM3_REQUIRE(resent);
    KM3_CHECK_EQ(resent->attempts, 2);
    app->DeviceMessage(31, Envelope("ack", {{"command_id", Id(wire)},
                                            {"accepted", false},
                                            {"error_code", "EPERMISSION"}}));
    auto record = store->FindCommand(Id(wire));
    KM3_REQUIRE(record);
    KM3_CHECK_EQ(Json::parse(record->result_json)["data"]["execution_state"], "unknown");
    KM3_CHECK_EQ(record->timeout_at_ms, original_deadline);
    auto expired = store->ExpireCommands(original_deadline + 1);
    KM3_CHECK(!expired.empty());
    record = store->FindCommand(Id(wire));
    KM3_REQUIRE(record);
    KM3_CHECK_EQ(Json::parse(record->result_json)["data"]["execution_state"], "unknown");
    app->DeviceClose(31);
}
KM3_TEST(EmergencyFastResultBufferedBeforeDatabaseInsertAndNoRetransmit) {
    Register("emergency-device");
    Peer peer;
    Authenticate(40, peer, "emergency-device");
    Register("emergency-queue-blocker");
    auto ordinary = Command("emergency-queue-blocker");
    KM3_CHECK_EQ(Submit(ordinary).status, 202u);
    KM3_CHECK_EQ(Submit(Command("emergency-queue-blocker")).status, 429u);
    auto wire = Command("emergency-device", 1);
    const auto command_id = Id(wire);
    std::atomic<bool> no_prewrite{false};
    peer.on_send = [&](const std::string& text) {
        auto e = ParseEnvelope(text);
        if (e["type"] != "estop")
            return;
        no_prewrite = !store->FindCommand(command_id).has_value();
        // Run a genuinely separate thread to model the receiving worker overtaking persistence.
        std::thread receiver([&] {
            app->DeviceMessage(40,
                               Envelope("ack", {{"command_id", command_id}, {"accepted", true}}));
            app->DeviceMessage(40, Envelope("result", {{"command_id", command_id},
                                                       {"success", true},
                                                       {"data",
                                                        {{"execution_state", "confirmed"},
                                                         {"completion_basis", "write_ack"}}}}));
        });
        receiver.join();
    };
    auto submitted = Submit(wire);
    app->Tick();
    KM3_CHECK_EQ(submitted.status, 202u);
    KM3_CHECK(no_prewrite);
    auto record = store->FindCommand(command_id);
    KM3_REQUIRE(record);
    KM3_CHECK_EQ(record->status, "completed");
    KM3_CHECK_EQ(record->attempts, 1);
    KM3_CHECK_EQ(peer.CountType("estop"), 1);
    KM3_CHECK_EQ(Submit(wire).status, 200u);
    KM3_CHECK_EQ(peer.CountType("estop"), 1);
    peer.on_send = {};
    app->DeviceClose(40);
    Peer reconnect;
    Authenticate(41, reconnect, "emergency-device");
    KM3_CHECK_EQ(reconnect.CountType("estop"), 0);
    app->DeviceClose(41);
}
KM3_TEST(BlockedEmergencyPersistenceDoesNotDelayAnotherDeviceEmergency) {
    Register("emergency-first");
    Register("emergency-second");
    Peer first, second;
    Authenticate(42, first, "emergency-first");
    Authenticate(43, second, "emergency-second");
    auto first_wire = Command("emergency-first", 1, 60000);
    const auto first_id = Id(first_wire);
    Query("CREATE FUNCTION block_first_emergency() RETURNS trigger LANGUAGE plpgsql AS $$ BEGIN "
          "IF NEW.command_id='" +
          first_id +
          "'::uuid THEN PERFORM pg_advisory_xact_lock(76348192); "
          "END IF; RETURN NEW; END $$");
    Query("CREATE TRIGGER block_first_emergency BEFORE INSERT ON device_commands "
          "FOR EACH ROW EXECUTE FUNCTION block_first_emergency()");
    auto holder = store->Pool().Acquire();
    pqxx::work lock(holder.Connection());
    lock.exec("SELECT pg_advisory_xact_lock(76348192)");
    KM3_CHECK_EQ(Submit(first_wire).status, 202u);
    KM3_CHECK_EQ(first.CountType("estop"), 1);
    std::thread maintenance([] { app->Tick(); });
    bool blocked = false;
    for (int i = 0; i < 100 && !blocked; ++i) {
        blocked = Query("SELECT count(*) FROM pg_locks WHERE locktype='advisory' "
                        "AND objid=76348192 AND NOT granted")[0][0] != "0";
        if (!blocked)
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    KM3_CHECK(blocked);
    auto second_wire = Command("emergency-second", 1, 200);
    auto start = MonotonicTimeMs();
    auto response = Submit(second_wire);
    KM3_CHECK_EQ(response.status, 202u);
    KM3_CHECK(MonotonicTimeMs() - start < 150);
    KM3_CHECK_EQ(second.CountType("estop"), 1);
    lock.commit();
    maintenance.join();
    Query("DROP TRIGGER block_first_emergency ON device_commands");
    Query("DROP FUNCTION block_first_emergency()");
    app->Tick();
    app->DeviceClose(42);
    app->DeviceClose(43);
}
KM3_TEST(EmergencyLatePersistenceKeepsSendTimeAndBufferedResult) {
    Register("late-emergency-device");
    Peer peer;
    Authenticate(45, peer, "late-emergency-device");
    auto wire = Command("late-emergency-device", 1, 50);
    const auto id = Id(wire);
    peer.on_send = [&](const std::string& text) {
        if (ParseEnvelope(text)["type"] != "estop")
            return;
        std::thread receiver([&] {
            app->DeviceMessage(45, Envelope("ack", {{"command_id", id}, {"accepted", true}}));
            app->DeviceMessage(45, Envelope("result", {{"command_id", id},
                                                       {"success", true},
                                                       {"data",
                                                        {{"execution_state", "confirmed"},
                                                         {"completion_basis", "write_ack"}}}}));
        });
        receiver.join();
        // Deliberately hold the post-send return until the signed deadline has elapsed.
        std::this_thread::sleep_for(std::chrono::milliseconds(80));
    };
    auto response = Submit(wire);
    app->Tick();
    KM3_CHECK_EQ(response.status, 202u);
    auto record = store->FindCommand(id);
    KM3_REQUIRE(record);
    KM3_CHECK_EQ(record->status, "completed");
    KM3_CHECK_EQ(record->attempts, 1);
    KM3_CHECK_EQ(Json::parse(record->result_json)["data"]["execution_state"], "confirmed");
    KM3_CHECK_EQ(peer.CountType("estop"), 1);
    peer.on_send = {};
    app->DeviceClose(45);
}
KM3_TEST(EmergencyPartialReplayDatabaseFailureRetriesWithoutResend) {
    Register("retry-emergency-device");
    Peer peer;
    Authenticate(46, peer, "retry-emergency-device");
    auto wire = Command("retry-emergency-device", 1, 60000);
    const auto id = Id(wire);
    Query("CREATE FUNCTION fail_emergency_result() RETURNS trigger LANGUAGE plpgsql AS $$ BEGIN "
          "IF NEW.command_id='" +
          id +
          "'::uuid AND NEW.result_received_at IS NOT NULL THEN "
          "RAISE EXCEPTION 'injected fixture result write failure'; END IF; RETURN NEW; END $$");
    Query("CREATE TRIGGER fail_emergency_result BEFORE UPDATE ON device_commands "
          "FOR EACH ROW EXECUTE FUNCTION fail_emergency_result()");
    peer.on_send = [&](const std::string& text) {
        if (ParseEnvelope(text)["type"] != "estop")
            return;
        app->DeviceMessage(46, Envelope("ack", {{"command_id", id}, {"accepted", true}}));
        app->DeviceMessage(46, Envelope("result", {{"command_id", id},
                                                   {"success", true},
                                                   {"data",
                                                    {{"execution_state", "confirmed"},
                                                     {"completion_basis", "write_ack"}}}}));
    };
    auto response = Submit(wire);
    app->Tick();
    KM3_CHECK_EQ(response.status, 202u);
    auto before = store->FindCommand(id);
    KM3_REQUIRE(before);
    KM3_CHECK_EQ(before->status, "acked");
    KM3_CHECK_EQ(before->attempts, 1);
    KM3_CHECK_EQ(Json::parse(before->result_json)["data"]["execution_state"], "unknown");
    KM3_CHECK_EQ(Query("SELECT result_received_at IS NULL FROM device_commands WHERE command_id='" +
                       id + "'::uuid")[0][0],
                 "t");
    Query("DROP TRIGGER fail_emergency_result ON device_commands");
    Query("DROP FUNCTION fail_emergency_result()");
    // Close first: a retry must preserve authenticated events independently of socket lifetime.
    peer.on_send = {};
    app->DeviceClose(46);
    std::this_thread::sleep_for(std::chrono::milliseconds(1005));
    app->Tick();
    auto after = store->FindCommand(id);
    KM3_REQUIRE(after);
    KM3_CHECK_EQ(after->status, "completed");
    KM3_CHECK_EQ(after->attempts, 1);
    KM3_CHECK_EQ(Json::parse(after->result_json)["data"]["execution_state"], "confirmed");
    KM3_CHECK_EQ(peer.CountType("estop"), 1);
}
KM3_TEST(OnlyHeartbeatRefreshesLivenessAndFrontendScopeIsEnforced) {
    Register("heartbeat-device");
    Peer peer;
    Authenticate(50, peer, "heartbeat-device");
    std::this_thread::sleep_for(std::chrono::milliseconds(config.heartbeat_timeout_ms + 5));
    app->DeviceMessage(50, Envelope("status", {{"sample_seq", "1"}}));
    app->HeartbeatTick();
    app->Tick();
    KM3_CHECK_EQ(peer.ClosedCode(), 4001);
    KM3_CHECK_EQ(store->FindDevice("heartbeat-device")->status, "offline");
    Peer frontend;
    KM3_CHECK_EQ(app->FrontendOpen(51, operator_auth, frontend.Callbacks()).status, 200u);
    app->FrontendMessage(51, Envelope("subscribe", {{"device_id", "heartbeat-device"}}));
    KM3_CHECK_EQ(frontend.ClosedCode(), 4002);
    app->FrontendClose(51);
}
KM3_TEST(FailedOfflineWriteRetriesAndCannotMarkReplacementOffline) {
    Register("offline-recovery-device");
    Peer first, replacement;
    Authenticate(70, first, "offline-recovery-device");
    Json sample = {{"boot_id", "11111111-1111-4111-8111-111111111111"},
                   {"sample_seq", "18446744073709551615"}};
    app->DeviceMessage(70, Envelope("status", sample));
    auto original = store->FindDevice("offline-recovery-device");
    KM3_REQUIRE(original);
    Query("CREATE FUNCTION fail_offline_write() RETURNS trigger LANGUAGE plpgsql AS $$ BEGIN "
          "IF NEW.device_id='offline-recovery-device' AND NEW.status='offline' THEN "
          "RAISE EXCEPTION 'injected fixture offline write failure'; END IF; RETURN NEW; END $$");
    Query("CREATE TRIGGER fail_offline_write BEFORE UPDATE ON devices "
          "FOR EACH ROW EXECUTE FUNCTION fail_offline_write()");
    app->DeviceClose(70);
    KM3_CHECK_EQ(store->FindDevice("offline-recovery-device")->status, "online");
    auto response = app->HandleHttp(
        {"GET", "/api/v1/devices/offline-recovery-device/status", admin_auth, "", ""});
    KM3_CHECK_EQ(Json::parse(response.body)["data"]["status"], "offline");
    Authenticate(71, replacement, "offline-recovery-device");
    app->Tick();
    KM3_CHECK_EQ(store->FindDevice("offline-recovery-device")->status, "online");
    app->DeviceClose(70);  // Repeated old close cannot retire the replacement.
    KM3_CHECK_EQ(store->FindDevice("offline-recovery-device")->status, "online");
    app->DeviceClose(71);
    response = app->HandleHttp(
        {"GET", "/api/v1/devices/offline-recovery-device/status", admin_auth, "", ""});
    KM3_CHECK_EQ(Json::parse(response.body)["data"]["status"], "offline");
    auto before_retry = store->FindDevice("offline-recovery-device");
    KM3_REQUIRE(before_retry);
    Query("DROP TRIGGER fail_offline_write ON devices");
    Query("DROP FUNCTION fail_offline_write()");
    app->Tick();
    auto durable = store->FindDevice("offline-recovery-device");
    KM3_REQUIRE(durable);
    KM3_CHECK_EQ(durable->status, "offline");
    KM3_CHECK_EQ(durable->last_seen_ms, before_retry->last_seen_ms);
    KM3_CHECK_EQ(Json::parse(durable->state_json), sample);
}
KM3_TEST(InitializationRetriesAndPartitionFailureDoesNotGateCommandChannel) {
    auto retry_config = config;
    const auto directory =
        std::filesystem::temp_directory_path() /
        ("km3-application-init-" + std::to_string(getpid()) + "-" + std::to_string(WallTimeMs()));
    KM3_REQUIRE(!std::filesystem::exists(directory));
    retry_config.migrations_path = directory.string();
    retry_config.partition_maintenance_interval_ms = 1000;
    Application retry(*store, retry_config);
    KM3_CHECK_EQ(retry.HandleHttp({"GET", "/api/v1/healthz", "", "", ""}).status, 200u);
    retry.Tick();
    KM3_CHECK_EQ(retry.HandleHttp({"GET", "/api/v1/readyz", "", "", ""}).status, 503u);
    KM3_CHECK_EQ(retry.HandleHttp({"GET", "/api/v1/devices", admin_auth, "", ""}).status, 503u);
    Peer denied;
    retry.DeviceOpen(61, denied.Callbacks());
    KM3_CHECK_EQ(denied.ClosedCode(), 1013);
    KM3_CHECK_EQ(retry.FrontendOpen(62, admin_auth, denied.Callbacks()).status, 503u);
    std::filesystem::create_directory(directory);
    for (const auto& entry : std::filesystem::directory_iterator("server/migrations"))
        if (entry.path().extension() == ".sql")
            std::filesystem::copy_file(entry.path(), directory / entry.path().filename());
    retry.Tick();
    KM3_CHECK_EQ(retry.HandleHttp({"GET", "/api/v1/readyz", "", "", ""}).status, 200u);
    auto schema = config.database.schema;
    {
        auto lease = store->Pool().Acquire();
        pqxx::work tx(lease.Connection());
        tx.exec("REVOKE CREATE ON SCHEMA " + tx.quote_name(schema) + " FROM " +
                tx.quote_name(config.database.user));
        tx.commit();
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(1005));
    retry.Tick();
    auto health = retry.HandleHttp({"GET", "/api/v1/healthz", "", "", ""});
    KM3_CHECK_EQ(Json::parse(health.body)["data"]["partition_maintenance"], "degraded");
    KM3_CHECK_EQ(retry.HandleHttp({"GET", "/api/v1/readyz", "", "", ""}).status, 200u);
    auto wire = Command("scope-device", 2);
    KM3_CHECK_EQ(retry
                     .HandleHttp({"POST", "/api/v1/devices/scope-device/commands", admin_auth, wire,
                                  "127.0.0.1"})
                     .status,
                 202u);
    {
        auto lease = store->Pool().Acquire();
        pqxx::work tx(lease.Connection());
        tx.exec("GRANT CREATE ON SCHEMA " + tx.quote_name(schema) + " TO " +
                tx.quote_name(config.database.user));
        tx.commit();
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(1005));
    retry.Tick();
    health = retry.HandleHttp({"GET", "/api/v1/healthz", "", "", ""});
    KM3_CHECK_EQ(Json::parse(health.body)["data"]["partition_maintenance"], "ok");
    std::filesystem::remove_all(directory);
}
KM3_TEST(FirstAdministratorCliRefusesExistingUsersWithoutDisclosingPassword) {
    std::istringstream input("offline-cli-password\n");
    std::ostringstream output, error;
    auto result =
        RunCli(*store, config, {"--create-admin", "second-admin", "second@offline.invalid"}, input,
               output, error);
    KM3_REQUIRE(result);
    KM3_CHECK_EQ(*result, 1);
    KM3_CHECK(!store->FindUser("second-admin"));
    KM3_CHECK(output.str().find("offline-cli-password") == std::string::npos);
    KM3_CHECK(error.str().find("offline-cli-password") == std::string::npos);
}
KM3_TEST(LoginAdmissionDummyArgonAndNoAccountMutation) {
    std::int64_t now = 1000;
    int verification_count = 0, dummy_count = 0;
    AuthService isolated(*store, 120, [&] { return now; },
                         [&](const std::string& password, const std::string& hash) {
                             ++verification_count;
                             if (hash == DummyPasswordHash()) ++dummy_count;
                             return VerifyPassword(password, hash);
                         });
    const auto before = store->FindUser("fixture-admin");
    bool limited = true;
    KM3_CHECK(!isolated.Login("fixture-admin", "synthetic-wrong", 1000, "127.0.0.1", &limited));
    KM3_CHECK(!limited);
    KM3_CHECK_EQ(verification_count, 1);
    KM3_CHECK(!isolated.Login("fixture-admin", "synthetic-wrong", 1000, "127.0.0.1", &limited));
    KM3_CHECK(limited);
    KM3_CHECK_EQ(verification_count, 1);
    KM3_CHECK(!isolated.Login("unknown-synthetic-user", "synthetic-wrong", 1000, "127.0.0.1", &limited));
    KM3_CHECK(!limited);
    KM3_CHECK_EQ(verification_count, 2);
    KM3_CHECK_EQ(dummy_count, 1);
    const auto after = store->FindUser("fixture-admin");
    KM3_REQUIRE(before && after);
    KM3_CHECK_EQ(after->password_hash, before->password_hash);
    KM3_CHECK_EQ(after->status, before->status);
    KM3_CHECK(!store->FindUser("unknown-synthetic-user"));
    now += 1000;
    KM3_CHECK(isolated.Login("fixture-admin", "offline-fixture-password", 1000, "127.0.0.1", &limited).has_value());
    KM3_CHECK(!limited);
    KM3_CHECK_EQ(verification_count, 3);
    KM3_CHECK(!isolated.Login("oversized-password-fixture", std::string(1025, 'x'), 1000,
                             "127.0.0.1", &limited));
    KM3_CHECK(!limited);
    KM3_CHECK_EQ(verification_count, 4);
    KM3_CHECK_EQ(dummy_count, 2);
}
KM3_TEST(HttpLoginAndHelloLimitPreserveHealthAndReady) {
    Config restricted = config;
    restricted.rate_limit_per_min = 1;
    Application limited(*store, restricted);
    limited.Tick();
    auto login = [&](const std::string& username) {
        return limited.HandleHttp({"POST", "/api/v1/auth/login", "",
            Json{{"username", username}, {"password", "synthetic-wrong"}}.dump(), "127.0.0.1"});
    };
    KM3_CHECK_EQ(login("unknown-rate-fixture").status, 401U);
    const auto rejected = login("another-rate-fixture");
    KM3_CHECK_EQ(rejected.status, 429U);
    KM3_CHECK_EQ(Json::parse(rejected.body)["error"]["code"], "ERATE_LIMIT");
    KM3_CHECK_EQ(limited.HandleHttp({"GET", "/healthz", "", "", ""}).status, 200U);
    KM3_CHECK_EQ(limited.HandleHttp({"GET", "/readyz", "", "", ""}).status, 200U);
    Register("hello-rate-fixture");
    Application hello_limited(*store, restricted);
    hello_limited.Tick();
    Peer first, second;
    hello_limited.DeviceOpen(901, first.Callbacks());
    hello_limited.DeviceMessage(901, Envelope("hello", {{"device_id", "hello-rate-fixture"},
                                                       {"protocol_version", "1.0"}}));
    KM3_CHECK_EQ(first.CountType("challenge"), 1);
    hello_limited.DeviceOpen(902, second.Callbacks());
    hello_limited.DeviceMessage(902, Envelope("hello", {{"device_id", "hello-rate-fixture"},
                                                       {"protocol_version", "1.0"}}));
    KM3_CHECK_EQ(second.CountType("challenge"), 0);
    KM3_CHECK_EQ(second.ClosedCode(), 1013);
    KM3_CHECK_EQ(hello_limited.HandleHttp({"GET", "/healthz", "", "", ""}).status, 200U);
    hello_limited.DeviceClose(901);
    hello_limited.DeviceClose(902);
}
KM3_TEST(NewOrdinaryAdmissionTimeBoundsAndDuplicateStability) {
    Register("time-bound-fixture");
    KM3_CHECK_EQ(Submit(Command("time-bound-fixture", 3, 60001)).status, 400U);
    KM3_CHECK_EQ(Submit(Command("time-bound-fixture", 3, 60000, WallTimeMs() + 60000)).status, 400U);
    auto original = Command("time-bound-fixture", 3, 60000);
    KM3_CHECK_EQ(Submit(original).status, 202U);
    Config tighter = config;
    tighter.timeout_max_ms = 1;
    tighter.future_skew_ms = 0;
    Application tightened(*store, tighter);
    tightened.Tick();
    auto duplicate = tightened.HandleHttp({"POST", "/api/v1/devices/time-bound-fixture/commands",
                                           admin_auth, original, "127.0.0.1"});
    KM3_CHECK_EQ(duplicate.status, 200U);
    KM3_CHECK_EQ(store->FindCommand(Id(original))->envelope, original);
    Register("other-device-time-fixture");
    KM3_CHECK_EQ(Submit(Command("other-device-time-fixture")).status, 202U);
    // Existing STOP TTL/auth semantics remain unchanged; no new max/skew gate applies.
    KM3_CHECK_EQ(Submit(Command("time-bound-fixture", 1, 60001, WallTimeMs() + 60000)).status, 202U);
}
int main() {
    if (Env("KM3_TEST_PG_ENABLE", "") != "1") {
        std::fprintf(stderr, "NOT RUN: real PostgreSQL16 requires KM3_TEST_PG_ENABLE=1\n");
        return 77;
    }
    config.database.host = Env("KM3_TEST_PG_HOST", "/var/run/postgresql");
    config.database.port = static_cast<std::uint16_t>(std::stoi(Env("KM3_TEST_PG_PORT", "5432")));
    config.database.user = Env("KM3_TEST_PG_USER", Env("USER", ""));
    config.database.dbname = "km3_framework_test";
    config.database.password_env = "KM3_TEST_PG_PASSWORD";
    config.database.schema =
        "km3_m3_application_" + std::to_string(getpid()) + "_" + std::to_string(WallTimeMs());
    config.max_command_queue = 1;
    config.challenge_ttl_ms = 100;
    config.auth_timeout_ms = 200;
    config.heartbeat_timeout_ms = 150;
    config.heartbeat_interval_ms = 50;
    auto plain = config.database;
    plain.schema.clear();
    DatabasePool owner(plain);
    bool created = false;
    int rc = 1;
    try {
        {
            auto lease = owner.Acquire();
            pqxx::work tx(lease.Connection());
            if (tx.exec("SHOW server_version_num")[0][0].as<int>() / 10000 != 16)
                throw std::runtime_error("PostgreSQL16 required");
            tx.exec("CREATE SCHEMA " + tx.quote_name(config.database.schema));
            tx.commit();
            created = true;
        }
        std::printf("fixture db=km3_framework_test schema=%s owner=%s\n",
                    config.database.schema.c_str(), config.database.user.c_str());
        store = std::make_unique<Store>(config.database);
        store->Migrate("server/migrations");
        app = std::make_unique<Application>(*store, config);
        app->Tick();
        auto hash = HashPassword("offline-fixture-password");
        admin = store->CreateUser(
            {0, "fixture-admin", "admin@offline.invalid", hash, "superadmin", "active"}, true);
        viewer = store->CreateUser(
            {0, "fixture-viewer", "viewer@offline.invalid", hash, "viewer", "active"});
        operator_user = store->CreateUser(
            {0, "fixture-operator", "operator@offline.invalid", hash, "operator", "active"});
        admin_auth = Login("fixture-admin");
        viewer_auth = Login("fixture-viewer");
        operator_auth = Login("fixture-operator");
        if (sodium_init() < 0)
            throw std::runtime_error("crypto init failed");
        device_public.resize(32);
        device_secret.resize(64);
        crypto_sign_keypair(device_public.data(), device_secret.data());
        rc = km3test::RunAll();
    } catch (const std::exception& e) {
        std::fprintf(stderr, "fixture failed: %s\n", e.what());
        rc = 1;
    }
    app.reset();
    store.reset();
    if (created)
        try {
            auto lease = owner.Acquire();
            pqxx::work tx(lease.Connection());
            tx.exec("DROP SCHEMA " + tx.quote_name(config.database.schema) + " CASCADE");
            tx.commit();
            std::printf("fixture schema cleanup=removed\n");
        } catch (const std::exception&) {
            std::fprintf(stderr, "fixture schema cleanup=FAILED\n");
            rc = 1;
        }
    return rc;
}
