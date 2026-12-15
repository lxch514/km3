#include "km3/server/application.hpp"
#include "km3/server/runtime.hpp"
#include <cstdio>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

namespace {
void Usage() {
    std::cout << "Usage: km3-server --config FILE [--migrations-dir DIR] [operation]\n"
                 "  --migrate-only\n"
                 "  --create-admin USERNAME EMAIL (password from stdin)\n"
                 "  --register-device / --grant-device (see CLI validation)\n";
}
}

int main(int argc, char** argv) {
    std::setvbuf(stdout, nullptr, _IOLBF, 0);
    std::string config_path, migrations_path;
    std::vector<std::string> arguments;
    for (int index = 1; index < argc; ++index) {
        const std::string argument(argv[index]);
        if (argument == "--help" || argument == "-h") { Usage(); return 0; }
        if (argument == "--config" || argument == "-config" || argument == "--migrations-dir") {
            if (index + 1 == argc) { std::cerr << "missing argument value\n"; return 2; }
            if (argument == "--migrations-dir") migrations_path = argv[++index];
            else {
                if (!config_path.empty()) { std::cerr << "duplicate config option\n"; return 2; }
                config_path = argv[++index];
            }
        } else arguments.push_back(argument);
    }
    if (config_path.empty()) { Usage(); return 2; }
    try {
        auto config = km3::server::Config::Load(config_path);
        if (!migrations_path.empty()) { config.migrations_path = migrations_path; config.Validate(); }
        km3::server::Store store(config.database);
        if (const auto code = km3::server::RunCli(store, config, arguments, std::cin, std::cout, std::cerr)) return *code;
        if (!arguments.empty()) { std::cerr << "unknown command line operation\n"; return 2; }
        auto application = std::make_shared<km3::server::Application>(store, config);
        km3::server::RuntimeHandlers handlers;
        handlers.http = [application](const auto& request) { return application->HandleHttp(request); };
        handlers.device_open = [application](auto id, auto callbacks) { application->DeviceOpen(id, std::move(callbacks)); };
        handlers.device_message = [application](auto id, const auto& text) { application->DeviceMessage(id, text); };
        handlers.device_heartbeat = [application](auto id, const auto& text) { return application->DeviceHeartbeat(id, text); };
        handlers.device_close = [application](auto id) { application->DeviceClose(id); };
        handlers.frontend_open = [application](auto id, const auto& auth, auto callbacks) { return application->FrontendOpen(id, auth, std::move(callbacks)); };
        handlers.frontend_message = [application](auto id, const auto& text) { application->FrontendMessage(id, text); };
        handlers.frontend_close = [application](auto id) { application->FrontendClose(id); };
        handlers.heartbeat_tick = [application] { application->HeartbeatTick(); };
        handlers.tick = [application] { application->Tick(); };
        handlers.is_urgent = [](auto text) { return km3::server::Application::IsUrgentMessage(text); };
        handlers.overload_response = [](auto text) { return km3::server::Application::OverloadResponse(text); };
        km3::server::Runtime runtime(config, std::move(handlers));
        std::cout << "km3-server listening " << config.listen << ':' << runtime.Port() << '\n';
        runtime.Run();
        std::cout << "km3-server stopped\n";
        return 0;
    } catch (const km3::server::StorageError&) {
        std::cerr << "database operation failed\n";
        return 3;
    } catch (const std::exception&) {
        // Library diagnostics may contain credentials or SQL. Only fixed
        // diagnostics cross the process boundary.
        std::cerr << "server configuration or startup failed\n";
        return 2;
    }
}
