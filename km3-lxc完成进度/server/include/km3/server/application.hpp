#pragma once

#include "km3/server/config.hpp"
#include "km3/server/storage.hpp"
#include <cstdint>
#include <functional>
#include <iosfwd>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace km3::server {
using ConnectionId = std::uint64_t;
struct HttpRequest {
    std::string method, target, authorization, body, remote_address;
};
struct HttpResponse {
    unsigned status = 200;
    std::string body;
    std::string content_type = "application/json";
};
struct WsCallbacks {
    // Must enqueue on the transport strand. Never perform synchronous socket IO.
    std::function<bool(std::string, bool)> send;
    std::function<void(std::uint16_t, std::string)> close;
};
// Blocking application work belongs on transport's worker pool, never an IO strand.
// Calls for each connection are ordered; Tick has its own ordered worker lane.
// The application mutex protects only in-memory registries; DB and callbacks run unlocked.
// Callbacks must remain valid until Close, and use weak transport ownership.
class Application {
public:
    Application(Store& store, Config config);
    ~Application();
    Application(const Application&) = delete;
    Application& operator=(const Application&) = delete;
    HttpResponse HandleHttp(const HttpRequest& request);
    void DeviceOpen(ConnectionId id, WsCallbacks callbacks);
    void DeviceMessage(ConnectionId id, const std::string& text);
    void DeviceClose(ConnectionId id);
    // Authenticate before accepting the WebSocket; 200 means accepted.
    HttpResponse FrontendOpen(ConnectionId id, const std::string& authorization,
                              WsCallbacks callbacks);
    void FrontendMessage(ConnectionId id, const std::string& text);
    void FrontendClose(ConnectionId id);
    // IO-safe heartbeat scheduling; no DB, Argon2 or waiting for business work.
    void HeartbeatTick();
    bool DeviceHeartbeat(ConnectionId id, const std::string& text);
    void Tick();
    static bool IsUrgentMessage(std::string_view text);
    static std::string OverloadResponse(std::string_view text);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
// nullopt: no CLI operation selected. Password input is never echoed on a terminal.
std::optional<int> RunCli(Store& store, const Config& config,
                          const std::vector<std::string>& arguments, std::istream& input,
                          std::ostream& output, std::ostream& error);
}  // namespace km3::server
