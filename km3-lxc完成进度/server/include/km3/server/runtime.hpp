#pragma once

#include "km3/server/application.hpp"
#include <functional>
#include <memory>
#include <string_view>

namespace km3::server {

// The production entry point binds these to Application. Tests can use a
// deterministic peer without adding an authentication bypass to the executable.
struct RuntimeHandlers {
    std::function<HttpResponse(const HttpRequest&)> http;
    std::function<void(ConnectionId, WsCallbacks)> device_open;
    std::function<void(ConnectionId, const std::string&)> device_message;
    std::function<bool(ConnectionId, const std::string&)> device_heartbeat;
    std::function<void(ConnectionId)> device_close;
    std::function<HttpResponse(ConnectionId, const std::string&, WsCallbacks)> frontend_open;
    std::function<void(ConnectionId, const std::string&)> frontend_message;
    std::function<void(ConnectionId)> frontend_close;
    std::function<void()> tick;
    std::function<void()> heartbeat_tick;
    std::function<bool(std::string_view)> is_urgent;
    std::function<std::string(std::string_view)> overload_response;
};

class Runtime {
public:
    Runtime(Config config, RuntimeHandlers handlers);
    ~Runtime();
    Runtime(const Runtime&) = delete;
    Runtime& operator=(const Runtime&) = delete;
    // Constructor binds the configured address. Port() exposes an OS-assigned
    // ephemeral port for localhost test fixtures. Run blocks until Stop/signal.
    std::uint16_t Port() const;
    void Run();
    void Stop();
private:
    struct Impl;
    std::shared_ptr<Impl> impl_;
};

}  // namespace km3::server
