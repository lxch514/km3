#include "km3/server/runtime.hpp"

#include <boost/asio.hpp>
#include <boost/beast/core.hpp>
#include <boost/beast/http.hpp>
#include <boost/beast/websocket.hpp>
#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <ctime>
#include <map>
#include <thread>
#include <algorithm>
#include <utility>

namespace km3::server {
namespace net = boost::asio;
namespace beast = boost::beast;
namespace http = beast::http;
namespace websocket = beast::websocket;
using Tcp = net::ip::tcp;
using Error = boost::system::error_code;
using namespace std::chrono_literals;
namespace {
constexpr std::size_t kMaxConnections = 128;
constexpr std::size_t kNormalFrames = 64;
constexpr std::size_t kUrgentFrames = 8;
constexpr std::size_t kMaxPendingRequests = 128;
constexpr std::size_t kMaxPendingMessages = 32;

struct Budget {
    // Counts admission tickets, including posts not yet run on the IO strand.
    // The actual socket queues are exclusively owned by that strand.
    std::atomic<std::size_t> frames{0}, bytes{0};
    bool Reserve(std::size_t size, std::size_t max_frames, std::size_t max_bytes) {
        auto count = frames.load();
        do {
            if (count >= max_frames) return false;
        } while (!frames.compare_exchange_weak(count, count + 1));
        auto total = bytes.load();
        do {
            if (size > max_bytes || total > max_bytes - size) {
                frames.fetch_sub(1);
                return false;
            }
        } while (!bytes.compare_exchange_weak(total, total + size));
        return true;
    }
    void Release(std::size_t size) { bytes.fetch_sub(size); frames.fetch_sub(1); }
};
Config Checked(Config config) { config.Validate(); return config; }
std::string NowTimestamp() {
    const auto now = std::time(nullptr);
    std::tm utc{};
    gmtime_r(&now, &utc);
    char timestamp[32]{};
    std::strftime(timestamp, sizeof(timestamp), "%Y-%m-%dT%H:%M:%SZ", &utc);
    return timestamp;
}
HttpResponse Alive() {
    return {200, std::string(R"({"success":true,"data":{"status":"alive"},"error":null,"ts":")") + NowTimestamp() + "\"}"};
}
HttpResponse Failure(unsigned status, const char* code, const char* message) {
    // All fields originate in fixed transport diagnostics, never user input.
    return {status, std::string(R"({"success":false,"data":null,"error":{"code":")") + code +
        R"(","message":")" + message + R"("},"ts":")" + NowTimestamp() + "\"}"};
}
HttpResponse Unavailable() { return Failure(503, "EUNAVAILABLE", "service unavailable"); }
}  // namespace

struct Runtime::Impl : std::enable_shared_from_this<Runtime::Impl> {
    struct Connection;
    Config config;
    RuntimeHandlers handlers;
    net::io_context io{2};
    net::strand<net::io_context::executor_type> control{net::make_strand(io)};
    Tcp::acceptor acceptor{control};
    net::signal_set signals{control, SIGINT, SIGTERM};
    net::steady_timer tick_timer{control}, shutdown_timer{control};
    net::thread_pool workers;
    net::thread_pool urgent_workers{1}, maintenance_workers{1};
    std::map<ConnectionId, std::shared_ptr<Connection>> connections;
    std::atomic<bool> stopping{false}, tick_busy{false};
    std::atomic<std::size_t> requests{0}, urgent_requests{0}, jobs{0};
    Budget ingress_budget;
    ConnectionId next_id = 1;
    std::uint16_t port = 0;

    Impl(Config value, RuntimeHandlers hooks)
        : config(Checked(std::move(value))), handlers(std::move(hooks)),
          workers(static_cast<std::size_t>(std::max(4, config.worker_threads))) {
        config.Validate();
        const auto address = net::ip::make_address(config.listen);
        if (address.is_unspecified()) throw std::invalid_argument("wildcard listen address is forbidden");
        const Tcp::endpoint endpoint(address, config.port);
        acceptor.open(endpoint.protocol());
        acceptor.set_option(net::socket_base::reuse_address(true));
        acceptor.bind(endpoint);
        acceptor.listen(net::socket_base::max_listen_connections);
        port = acceptor.local_endpoint().port();
    }
    template<class Executor, class Function>
    void Work(Executor& executor, Function operation) {
        jobs.fetch_add(1);
        net::post(executor, [self = shared_from_this(), operation = std::move(operation)]() mutable {
            try { operation(); } catch (...) {}
            self->jobs.fetch_sub(1);
        });
    }
    void Accept();
    void Tick() {
        tick_timer.expires_after(1s);
        tick_timer.async_wait([self = shared_from_this()](Error ec) {
            if (ec || self->stopping) return;
            if (self->handlers.heartbeat_tick) self->handlers.heartbeat_tick();
            if (self->handlers.tick && !self->tick_busy.exchange(true)) {
                self->Work(self->maintenance_workers, [self] {
                    try { if (!self->stopping) self->handlers.tick(); } catch (...) {}
                    self->tick_busy = false;
                });
            }
            self->Tick();
        });
    }
    void Stop();
    ~Impl() {
        workers.stop(); urgent_workers.stop(); maintenance_workers.stop();
        workers.join(); urgent_workers.join(); maintenance_workers.join();
    }
};

struct Runtime::Impl::Connection : std::enable_shared_from_this<Connection> {
    std::shared_ptr<Impl> owner;
    ConnectionId id;
    websocket::stream<beast::tcp_stream> ws;
    net::strand<net::thread_pool::executor_type> lane;
    beast::flat_buffer buffer;
    std::optional<http::request_parser<http::string_body>> parser;
    http::request<http::string_body> request;
    std::optional<http::response<http::string_body>> response;
    Budget normal_budget, urgent_budget;
    struct Outbound { std::shared_ptr<std::string> text; bool urgent; };
    std::deque<Outbound> normal, urgent;
    std::optional<Outbound> writing;
    std::atomic<bool> finished{false};
    std::atomic<std::size_t> pending_messages{0};
    bool upgraded = false, device = false, domain_open = false, close_pending = false;
    websocket::close_reason close_reason;
    net::steady_timer close_timer;

    Connection(std::shared_ptr<Impl> server, ConnectionId value, Tcp::socket socket)
        : owner(std::move(server)), id(value), ws(std::move(socket)),
          lane(net::make_strand(owner->workers)), close_timer(ws.get_executor()) {}
    void Start() { ReadHttp(); }
    void ReadHttp() {
        parser.emplace();
        parser->body_limit(owner->config.max_request_bytes);
        parser->header_limit(16384);
        ws.next_layer().expires_after(10s);
        http::async_read(ws.next_layer(), buffer, *parser,
            [self = shared_from_this()](Error ec, std::size_t) {
                if (ec) {
                    if (ec == http::error::body_limit || ec == http::error::header_limit)
                        self->Reply(Failure(413, "EINVALID_REQUEST", "request too large"), false);
                    else self->Finish();
                    return;
                }
                self->request = self->parser->release();
                self->Route();
            });
    }
    HttpRequest Convert() const {
        Error ec;
        const auto remote = beast::get_lowest_layer(ws).socket().remote_endpoint(ec);
        return {std::string(request.method_string()), std::string(request.target()),
                std::string(request[http::field::authorization]), request.body(),
                ec ? std::string{} : remote.address().to_string()};
    }
    void Route() {
        auto input = Convert();
        const auto& prefix = owner->config.api_prefix;
        if (input.target == "/healthz" || input.target == "/readyz") input.target = prefix + input.target;
        if (input.method == "GET" && input.target == prefix + "/healthz") {
            Reply(Alive());
            return;
        }
        if (websocket::is_upgrade(request)) {
            if (!buffer.size() && (input.target == prefix + "/device/ws" || input.target == prefix + "/frontend/ws")) {
                device = input.target == prefix + "/device/ws";
                Upgrade(input.authorization);
            } else Reply(Failure(404, "ENOT_FOUND", "unknown websocket endpoint"), false);
            return;
        }
        const bool is_urgent = owner->handlers.is_urgent && owner->handlers.is_urgent(input.body);
        auto& counter = is_urgent ? owner->urgent_requests : owner->requests;
        const auto limit = is_urgent ? kUrgentFrames : kMaxPendingRequests;
        if (counter.fetch_add(1) >= limit) {
            counter.fetch_sub(1);
            Reply(Failure(429, "EBUSY", "request capacity exhausted"));
            return;
        }
        auto operation = [self = shared_from_this(), input = std::move(input), is_urgent] {
            HttpResponse result = Unavailable();
            try {
                if (!self->owner->stopping && self->owner->handlers.http)
                    result = self->owner->handlers.http(input);
            } catch (...) {}
            (is_urgent ? self->owner->urgent_requests : self->owner->requests).fetch_sub(1);
            net::post(self->ws.get_executor(), [self, result = std::move(result)]() mutable {
                if (!self->finished) self->Reply(std::move(result));
            });
        };
        if (is_urgent) owner->Work(owner->urgent_workers, std::move(operation));
        else owner->Work(lane, std::move(operation));
    }
    void Reply(HttpResponse value, bool keep_alive = true) {
        if (finished) return;
        response.emplace(static_cast<http::status>(value.status), request.version() ? request.version() : 11);
        response->set(http::field::server, "km3-server");
        response->set(http::field::content_type, value.content_type);
        response->keep_alive(keep_alive && request.keep_alive() && !owner->stopping);
        response->body() = std::move(value.body);
        response->prepare_payload();
        ws.next_layer().expires_after(10s);
        http::async_write(ws.next_layer(), *response,
            [self = shared_from_this()](Error ec, std::size_t) {
                const bool again = self->response && self->response->keep_alive();
                self->response.reset();
                if (ec || !again || self->owner->stopping) self->Finish();
                else self->ReadHttp();
            });
    }
    WsCallbacks Callbacks() {
        const std::weak_ptr<Connection> weak = shared_from_this();
        return {
            [weak](std::string text, bool is_urgent) {
                if (auto self = weak.lock()) return self->Send(std::move(text), is_urgent);
                return false;
            },
            [weak](std::uint16_t code, std::string reason) {
                if (auto self = weak.lock()) net::post(self->ws.get_executor(),
                    [self, code, reason = std::move(reason)] { self->Close(code, reason); });
            }};
    }
    void Upgrade(const std::string& authorization) {
        if (owner->requests.fetch_add(1) >= kMaxPendingRequests) {
            owner->requests.fetch_sub(1);
            Reply(Failure(429, "EBUSY", "request capacity exhausted"), false);
            return;
        }
        owner->Work(lane, [self = shared_from_this(), authorization] {
            HttpResponse result = Unavailable();
            try {
                if (!self->owner->stopping) {
                    if (self->device && self->owner->handlers.device_open) {
                        self->owner->handlers.device_open(self->id, self->Callbacks());
                        result = {200, "{}"};
                    } else if (!self->device && self->owner->handlers.frontend_open)
                        result = self->owner->handlers.frontend_open(self->id, authorization, self->Callbacks());
                }
            } catch (...) {}
            self->owner->requests.fetch_sub(1);
            // domain_open is read/written only on the IO strand.
            net::post(self->ws.get_executor(), [self, result = std::move(result)]() mutable {
                self->domain_open = result.status == 200;
                if (self->finished) { self->NotifyClose(); return; }
                if (result.status != 200) { self->Reply(std::move(result), false); return; }
                self->ws.next_layer().expires_never();
                // Application heartbeats, not arbitrary WebSocket traffic, own liveness.
                self->ws.set_option(websocket::stream_base::timeout{10s, websocket::stream_base::none(), false});
                self->ws.read_message_max(self->owner->config.max_request_bytes);
                self->ws.async_accept(self->request, [self](Error ec) {
                    if (ec) { self->Finish(); return; }
                    self->upgraded = true;
                    if (self->close_pending) self->BeginClose();
                    else { self->Write(); self->ReadWs(); }
                });
            });
        });
    }
    bool Send(std::string text, bool is_urgent) {
        if (finished || owner->stopping || text.size() > owner->config.max_request_bytes) return false;
        auto& budget = is_urgent ? urgent_budget : normal_budget;
        const auto max_frames = is_urgent ? kUrgentFrames : kNormalFrames;
        const auto max_bytes = owner->config.max_request_bytes * (is_urgent ? 8U : 2U);
        if (!budget.Reserve(text.size(), max_frames, max_bytes)) return false;
        net::post(ws.get_executor(), [self = shared_from_this(), text = std::make_shared<std::string>(std::move(text)), is_urgent] {
            if (self->finished || self->close_pending) {
                (is_urgent ? self->urgent_budget : self->normal_budget).Release(text->size());
                return;
            }
            (is_urgent ? self->urgent : self->normal).push_back({text, is_urgent});
            self->Write();
        });
        return true;
    }
    void Write() {
        if (!upgraded || writing || finished || close_pending) return;
        auto& queue = urgent.empty() ? normal : urgent;
        if (queue.empty()) return;
        writing = std::move(queue.front()); queue.pop_front();
        ws.text(true);
        ws.async_write(net::buffer(*writing->text), [self = shared_from_this()](Error ec, std::size_t) {
            auto& budget = self->writing->urgent ? self->urgent_budget : self->normal_budget;
            budget.Release(self->writing->text->size());
            self->writing.reset();
            if (ec) self->Finish();
            else if (self->close_pending) self->BeginClose();
            else self->Write();
        });
    }
    void ReadWs() {
        if (finished || close_pending) return;
        ws.async_read(buffer, [self = shared_from_this()](Error ec, std::size_t) {
            if (ec) { self->Finish(); return; }
            if (!self->ws.got_text()) { self->buffer.consume(self->buffer.size()); self->Close(1003, "text messages required"); return; }
            auto text = beast::buffers_to_string(self->buffer.data());
            self->buffer.consume(self->buffer.size());
            if (self->device && self->owner->handlers.device_heartbeat &&
                self->owner->handlers.device_heartbeat(self->id, text)) {
                self->ReadWs();
                return;
            }
            const bool is_urgent = self->owner->handlers.is_urgent && self->owner->handlers.is_urgent(text);
            auto& pending = is_urgent ? self->owner->urgent_requests : self->pending_messages;
            const auto limit = is_urgent ? kUrgentFrames : kMaxPendingMessages;
            bool admitted = pending.fetch_add(1) < limit;
            if (admitted && !is_urgent)
                admitted = self->owner->ingress_budget.Reserve(text.size(), kMaxPendingRequests,
                    self->owner->config.max_request_bytes * 8U);
            if (!admitted) {
                pending.fetch_sub(1);
                if (is_urgent) { self->Close(1013, "urgent capacity exhausted"); return; }
                // A normal flood cannot close the emergency lane. The domain
                // formats a correlated overload error without accepting work.
                if (self->owner->handlers.overload_response) {
                    const auto reply = self->owner->handlers.overload_response(text);
                    if (!reply.empty()) self->Send(reply, false);
                }
                self->ReadWs();
                return;
            }
            auto operation = [self, text = std::move(text), is_urgent] {
                try {
                    if (!self->finished && !self->owner->stopping) {
                        if (self->device && self->owner->handlers.device_message) self->owner->handlers.device_message(self->id, text);
                        else if (!self->device && self->owner->handlers.frontend_message) self->owner->handlers.frontend_message(self->id, text);
                    }
                } catch (...) {
                    net::post(self->ws.get_executor(), [self] { self->Close(1011, "application failure"); });
                }
                if (!is_urgent) self->owner->ingress_budget.Release(text.size());
                (is_urgent ? self->owner->urgent_requests : self->pending_messages).fetch_sub(1);
            };
            if (is_urgent) self->owner->Work(self->owner->urgent_workers, std::move(operation));
            else self->owner->Work(self->lane, std::move(operation));
            self->ReadWs();
        });
    }
    void Close(std::uint16_t code, const std::string& reason) {
        if (finished || close_pending) return;
        close_pending = true;
        close_reason.code = static_cast<websocket::close_code>(code);
        close_reason.reason = reason.substr(0, 120);
        close_timer.expires_after(1s);
        close_timer.async_wait([self = shared_from_this()](Error ec) { if (!ec) self->Finish(); });
        if (upgraded && !writing) BeginClose();
    }
    void BeginClose() {
        if (finished || writing) return;
        ws.async_close(close_reason, [self = shared_from_this()](Error) { self->Finish(); });
    }
    void NotifyClose() {
        if (!domain_open) return;
        domain_open = false;
        owner->Work(lane, [self = shared_from_this()] {
            try {
                if (self->device && self->owner->handlers.device_close) self->owner->handlers.device_close(self->id);
                else if (!self->device && self->owner->handlers.frontend_close) self->owner->handlers.frontend_close(self->id);
            } catch (...) {}
        });
    }
    void Finish() {
        if (finished.exchange(true)) return;
        Error ignored;
        close_timer.cancel(ignored);
        beast::get_lowest_layer(ws).socket().cancel(ignored);
        beast::get_lowest_layer(ws).socket().shutdown(Tcp::socket::shutdown_both, ignored);
        beast::get_lowest_layer(ws).socket().close(ignored);
        NotifyClose();
        // A write owns its buffer through completion; only queued frames can be
        // discarded here. Counters for posted admissions release on their strand.
        for (const auto& value : normal) normal_budget.Release(value.text->size());
        for (const auto& value : urgent) urgent_budget.Release(value.text->size());
        normal.clear(); urgent.clear();
        net::post(owner->control, [server = owner, value = id] { server->connections.erase(value); });
    }
};

void Runtime::Impl::Accept() {
    acceptor.async_accept(net::make_strand(io), [self = shared_from_this()](Error ec, Tcp::socket socket) {
        if (!ec && !self->stopping) {
            if (self->connections.size() < kMaxConnections) {
                const auto id = self->next_id++;
                auto connection = std::make_shared<Connection>(self, id, std::move(socket));
                self->connections.emplace(id, connection);
                net::post(connection->ws.get_executor(), [connection] { connection->Start(); });
            } else { Error ignored; socket.close(ignored); }
        }
        if (!self->stopping && self->acceptor.is_open()) self->Accept();
    });
}
void Runtime::Impl::Stop() {
    if (stopping.exchange(true)) return;
    net::post(control, [self = shared_from_this()] {
        Error ignored;
        self->acceptor.close(ignored); self->signals.cancel(ignored); self->tick_timer.cancel(ignored);
        for (const auto& entry : self->connections) {
            const auto peer = entry.second;
            net::post(peer->ws.get_executor(), [peer] {
                if (peer->upgraded) peer->Close(1001, "server shutdown");
                else peer->Finish();
            });
        }
        self->shutdown_timer.expires_after(1200ms);
        self->shutdown_timer.async_wait([self](Error) { self->io.stop(); });
    });
}
Runtime::Runtime(Config config, RuntimeHandlers handlers)
    : impl_(std::make_shared<Impl>(std::move(config), std::move(handlers))) {}
Runtime::~Runtime() {
    Stop();
    // Also release an instance constructed but never run (for example bind tests).
    impl_->io.restart();
    impl_->io.poll();
    Error ignored;
    impl_->shutdown_timer.cancel(ignored);
    impl_->io.restart();
    while (impl_->io.poll() != 0) {}
}
std::uint16_t Runtime::Port() const { return impl_->port; }
void Runtime::Stop() { impl_->Stop(); }
void Runtime::Run() {
    auto self = impl_;
    self->Accept(); self->Tick();
    self->signals.async_wait([self](Error ec, int) { if (!ec) self->Stop(); });
    std::thread second([self] { self->io.run(); });
    self->io.run();
    second.join();
    // Keep workers alive while draining their completions: a pre-upgrade DB
    // operation may finish after its socket closes and still need domain Close.
    const auto deadline = std::chrono::steady_clock::now() + 10s;
    self->io.restart();
    for (;;) {
        const auto completed = self->io.poll();
        if (self->jobs.load() == 0 && completed == 0) break;
        if (std::chrono::steady_clock::now() >= deadline) {
            std::fputs("graceful shutdown deadline exceeded\n", stderr);
            std::_Exit(4);
        }
        self->io.restart();
        std::this_thread::sleep_for(1ms);
    }
    self->workers.join(); self->urgent_workers.join(); self->maintenance_workers.join();
}
}  // namespace km3::server
