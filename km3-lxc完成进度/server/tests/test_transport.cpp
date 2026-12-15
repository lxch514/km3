#include "km3/server/runtime.hpp"
#include "test_harness.hpp"
#include <boost/asio.hpp>
#include <boost/beast/core.hpp>
#include <boost/beast/http.hpp>
#include <boost/beast/websocket.hpp>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <thread>

namespace {
namespace net = boost::asio;
namespace beast = boost::beast;
namespace http = beast::http;
namespace websocket = beast::websocket;
using Tcp = net::ip::tcp;
using namespace std::chrono_literals;
struct Fixture {
    km3::server::Runtime runtime;
    std::thread runner;
    static km3::server::Config Settings() {
        km3::server::Config config;
        config.port = 0; config.api_prefix = "/testing/v1";
        return config;
    }
    explicit Fixture(km3::server::RuntimeHandlers hooks)
        : runtime(Settings(), std::move(hooks)), runner([this] { runtime.Run(); }) {}
    ~Fixture() { runtime.Stop(); if (runner.joinable()) runner.join(); }
    Tcp::endpoint Endpoint() { return {net::ip::make_address("127.0.0.1"), runtime.Port()}; }
    http::response<http::string_body> Get(const std::string& path) {
        net::io_context io;
        Tcp::socket socket(io); socket.connect(Endpoint());
        http::request<http::string_body> request{http::verb::get, path, 11};
        request.set(http::field::host, "localhost"); request.keep_alive(false);
        http::write(socket, request);
        beast::flat_buffer buffer;
        http::response<http::string_body> result; http::read(socket, buffer, result);
        return result;
    }
};
}

KM3_TEST(health_alias_and_database_readiness_are_distinct) {
    km3::server::RuntimeHandlers hooks;
    hooks.http = [](const auto& request) {
        return km3::server::HttpResponse{request.target == "/testing/v1/readyz" ? 503U : 404U,
                                      R"({"success":false,"data":{"database_writable":false}})"};
    };
    Fixture fixture(std::move(hooks));
    KM3_CHECK(fixture.runtime.Port() != 0);
    KM3_CHECK_EQ(fixture.Get("/healthz").result_int(), 200U);
    KM3_CHECK_EQ(fixture.Get("/testing/v1/healthz").result_int(), 200U);
    KM3_CHECK_EQ(fixture.Get("/readyz").result_int(), 503U);
    KM3_CHECK_EQ(fixture.Get("/testing/v1/readyz").result_int(), 503U);
    KM3_CHECK_EQ(fixture.Get("/api/v1/healthz").result_int(), 404U);
}

KM3_TEST(http_keep_alive_and_request_body_limit) {
    km3::server::RuntimeHandlers hooks;
    hooks.http = [](const auto& request) { return km3::server::HttpResponse{200, request.body}; };
    Fixture fixture(std::move(hooks));
    net::io_context io; Tcp::socket socket(io); socket.connect(fixture.Endpoint());
    beast::flat_buffer buffer;
    for (int index = 0; index < 2; ++index) {
        http::request<http::string_body> request{http::verb::post, "/echo", 11};
        request.body() = std::to_string(index); request.prepare_payload();
        http::write(socket, request);
        http::response<http::string_body> result; http::read(socket, buffer, result);
        KM3_CHECK_EQ(result.body(), std::to_string(index));
        KM3_CHECK(result.keep_alive());
    }
    const std::string oversized = "POST /echo HTTP/1.1\r\nHost: localhost\r\nContent-Length: 1048577\r\n\r\n";
    net::write(socket, net::buffer(oversized));
    http::response<http::string_body> result; http::read(socket, buffer, result);
    KM3_CHECK_EQ(result.result_int(), 413U);
}

KM3_TEST(blocking_application_does_not_block_health_or_emergency_lane) {
    std::mutex mutex; std::condition_variable cv; bool release = false;
    std::atomic<int> entered{0};
    km3::server::RuntimeHandlers hooks;
    hooks.http = [&](const auto& request) {
        if (request.body != "urgent") {
            entered.fetch_add(1);
            std::unique_lock<std::mutex> lock(mutex); cv.wait(lock, [&] { return release; });
        }
        return km3::server::HttpResponse{200, "ok"};
    };
    hooks.is_urgent = [](auto body) { return body == "urgent"; };
    Fixture fixture(std::move(hooks));
    std::vector<std::thread> requests;
    for (int count = 0; count < 4; ++count) requests.emplace_back([&] { fixture.Get("/blocked"); });
    for (int count = 0; count < 200 && entered.load() != 4; ++count) std::this_thread::sleep_for(5ms);
    KM3_CHECK_EQ(entered.load(), 4);
    const auto begin = std::chrono::steady_clock::now();
    KM3_CHECK_EQ(fixture.Get("/healthz").result_int(), 200U);
    net::io_context io; Tcp::socket socket(io); socket.connect(fixture.Endpoint());
    http::request<http::string_body> request{http::verb::post, "/urgent", 11};
    request.body() = "urgent"; request.prepare_payload(); http::write(socket, request);
    beast::flat_buffer buffer; http::response<http::string_body> result; http::read(socket, buffer, result);
    KM3_CHECK_EQ(result.result_int(), 200U);
    KM3_CHECK(std::chrono::steady_clock::now() - begin < 1s);
    { std::lock_guard<std::mutex> lock(mutex); release = true; } cv.notify_all();
    for (auto& thread : requests) thread.join();
}

KM3_TEST(frontend_upgrade_authentication_and_close_code) {
    km3::server::RuntimeHandlers hooks;
    std::mutex mutex; km3::server::WsCallbacks callbacks;
    hooks.frontend_open = [&](auto, const auto& auth, auto cb) {
        if (auth != "Bearer fixture-ticket") return km3::server::HttpResponse{401, "denied"};
        std::lock_guard<std::mutex> lock(mutex); callbacks = std::move(cb);
        return km3::server::HttpResponse{200, "{}"};
    };
    Fixture fixture(std::move(hooks));
    net::io_context io;
    Tcp::socket denied(io); denied.connect(fixture.Endpoint());
    const std::string upgrade = "GET /testing/v1/frontend/ws HTTP/1.1\r\nHost: localhost\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Version: 13\r\nSec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\n\r\n";
    net::write(denied, net::buffer(upgrade));
    beast::flat_buffer rejected_buffer;
    http::response<http::string_body> refusal;
    http::read(denied, rejected_buffer, refusal);
    KM3_CHECK_EQ(refusal.result_int(), 401U);
    boost::system::error_code ec;
    websocket::stream<Tcp::socket> accepted(io); accepted.next_layer().connect(fixture.Endpoint());
    accepted.set_option(websocket::stream_base::decorator([](websocket::request_type& req) {
        req.set(http::field::authorization, "Bearer fixture-ticket");
    }));
    accepted.handshake("localhost", "/testing/v1/frontend/ws");
    { std::lock_guard<std::mutex> lock(mutex); callbacks.close(4001, "session revoked"); }
    beast::flat_buffer message; accepted.read(message, ec);
    KM3_CHECK_EQ(ec, websocket::error::closed);
    KM3_CHECK_EQ(accepted.reason().code, 4001U);
}

KM3_TEST(normal_ingress_overload_retains_urgent_lane) {
    std::mutex mutex; std::condition_variable cv; bool release = false;
    km3::server::WsCallbacks callbacks;
    std::atomic<bool> normal_started{false}, urgent_seen{false}, heartbeat_seen{false};
    km3::server::RuntimeHandlers hooks;
    hooks.device_open = [&](auto, auto cb) { std::lock_guard<std::mutex> lock(mutex); callbacks = std::move(cb); };
    hooks.device_heartbeat = [&](auto, const auto& text) {
        if (text != "heartbeat") return false;
        heartbeat_seen = true; return true;
    };
    hooks.device_message = [&](auto, const auto& text) {
        if (text == "urgent") {
            urgent_seen = true; km3::server::WsCallbacks cb;
            { std::lock_guard<std::mutex> lock(mutex); cb = callbacks; }
            cb.send("urgent-ok", true); return;
        }
        normal_started = true;
        std::unique_lock<std::mutex> lock(mutex); cv.wait(lock, [&] { return release; });
    };
    hooks.is_urgent = [](auto text) { return text == "urgent"; };
    hooks.overload_response = [](auto) { return "busy"; };
    Fixture fixture(std::move(hooks));
    net::io_context io; websocket::stream<Tcp::socket> peer(io); peer.next_layer().connect(fixture.Endpoint());
    peer.handshake("localhost", "/testing/v1/device/ws");
    for (int count = 0; count < 40; ++count) peer.write(net::buffer(std::string("normal")));
    peer.write(net::buffer(std::string("heartbeat")));
    peer.write(net::buffer(std::string("urgent")));
    bool saw_busy = false, saw_urgent = false;
    for (int count = 0; count < 10 && !saw_urgent; ++count) {
        beast::flat_buffer buffer; peer.read(buffer);
        const auto reply = beast::buffers_to_string(buffer.data());
        saw_busy |= reply == "busy"; saw_urgent |= reply == "urgent-ok";
    }
    KM3_CHECK(normal_started.load()); KM3_CHECK(urgent_seen.load()); KM3_CHECK(heartbeat_seen.load());
    KM3_CHECK(saw_busy); KM3_CHECK(saw_urgent);
    { std::lock_guard<std::mutex> lock(mutex); release = true; } cv.notify_all();
    peer.close(websocket::close_code::normal);
}

KM3_TEST(normal_output_backpressure_preserves_emergency_reservation) {
    std::mutex mutex; std::condition_variable cv; km3::server::WsCallbacks callbacks;
    km3::server::RuntimeHandlers hooks;
    hooks.device_open = [&](auto, auto cb) { std::lock_guard<std::mutex> lock(mutex); callbacks = std::move(cb); cv.notify_all(); };
    Fixture fixture(std::move(hooks));
    net::io_context io; websocket::stream<Tcp::socket> peer(io); peer.next_layer().connect(fixture.Endpoint());
    peer.handshake("localhost", "/testing/v1/device/ws");
    { std::unique_lock<std::mutex> lock(mutex); cv.wait(lock, [&] { return bool(callbacks.send); }); }
    int accepted = 0, rejected = 0;
    const std::string payload(1048576, 'x');
    for (int count = 0; count < 64; ++count) {
        if (callbacks.send(payload, false)) ++accepted; else ++rejected;
    }
    KM3_CHECK(accepted > 0); KM3_CHECK(rejected > 0);
    KM3_CHECK(callbacks.send("emergency", true));
    bool saw_emergency = false;
    for (int count = 0; count <= accepted && !saw_emergency; ++count) {
        beast::flat_buffer buffer; peer.read(buffer);
        saw_emergency = beast::buffers_to_string(buffer.data()) == "emergency";
    }
    KM3_CHECK(saw_emergency);
    peer.close(websocket::close_code::normal);
}

KM3_TEST(shutdown_reconciles_upgrade_finishing_after_socket_closes) {
    std::mutex mutex; std::condition_variable cv; bool release = false;
    std::atomic<bool> entered{false}; std::atomic<int> closed{0};
    km3::server::RuntimeHandlers hooks;
    hooks.frontend_open = [&](auto, const auto&, auto) {
        entered = true;
        std::unique_lock<std::mutex> lock(mutex); cv.wait(lock, [&] { return release; });
        return km3::server::HttpResponse{200, "{}"};
    };
    hooks.frontend_close = [&](auto) { closed.fetch_add(1); };
    Fixture fixture(std::move(hooks));
    net::io_context io; Tcp::socket socket(io); socket.connect(fixture.Endpoint());
    const std::string upgrade = "GET /testing/v1/frontend/ws HTTP/1.1\r\nHost: localhost\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Version: 13\r\nSec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\n\r\n";
    net::write(socket, net::buffer(upgrade));
    for (int count = 0; count < 200 && !entered; ++count) std::this_thread::sleep_for(5ms);
    KM3_CHECK(entered.load());
    fixture.runtime.Stop();
    std::this_thread::sleep_for(1500ms);
    { std::lock_guard<std::mutex> lock(mutex); release = true; } cv.notify_all();
    fixture.runner.join();
    KM3_CHECK_EQ(closed.load(), 1);
}

KM3_TEST_MAIN()
