#include "km3/core/runtime.hpp"
#include "km3/clock.hpp"
#include "km3/core/command_processor.hpp"
#include "km3/core/protocol_adapter.hpp"
#include "km3/core/safety_journal.hpp"
#include "km3/core/log_retention.hpp"
#include "km3/core/stop_correlations.hpp"
#include "km3/core/persistence_worker.hpp"
#include "state_refresh.hpp"
#include "km3/frame.hpp"
#include "km3/middleware/ipc.hpp"
#include "km3/video/catalog.hpp"
#include <boost/asio.hpp>
#include <boost/asio/ssl.hpp>
#include <boost/beast.hpp>
#include <boost/beast/ssl.hpp>
#include <boost/beast/websocket.hpp>
#include <boost/beast/websocket/ssl.hpp>
#include <deque>
#include <fcntl.h>
#include <filesystem>
#include <functional>
#include <map>
#include <nlohmann/json.hpp>
#include <openssl/ssl.h>
#include <optional>
#include <regex>
#include <set>
#include <sodium.h>
#include <sys/stat.h>
#include <unistd.h>
#include <zmq.h>

namespace km3::core {
namespace {
namespace asio = boost::asio;
namespace ssl = asio::ssl;
namespace beast = boost::beast;
namespace websocket = beast::websocket;
using tcp = asio::ip::tcp;
using Error = boost::system::error_code;
using Json = nlohmann::json;
constexpr size_t kMaxQueuedMessages = 128;
constexpr size_t kMaxQueuedBytes = 16U * 1024U * 1024U;

class DirectSession : public std::enable_shared_from_this<DirectSession> {
public:
    using Handler = std::function<void(protocol::Message, uint16_t)>;
    DirectSession(tcp::socket socket, Handler handler, std::function<void()> closed)
        : socket_(std::move(socket)), handler_(std::move(handler)), closed_(std::move(closed)),
          last_received_(MonotonicUs()) {}
    void Start() { ReadLength(); }
    void Close() {
        if (dead_)
            return;
        dead_ = true;
        Error error;
        socket_.cancel(error);
        socket_.shutdown(tcp::socket::shutdown_both, error);
        socket_.close(error);
        closed_();
    }
    uint64_t LastReceived() const { return last_received_; }
    void Send(protocol::Message message, std::optional<uint16_t> reply_sequence = std::nullopt) {
        if (dead_)
            return;
        const auto sequence = reply_sequence ? *reply_sequence : ++sequence_;
        message.set_seq_num(sequence);
        const auto bytes = message.SerializeAsString();
        auto frame = EncodeFrame(static_cast<FrameType>(message.type()), sequence,
                                 reinterpret_cast<const uint8_t*>(bytes.data()), bytes.size());
        if (writes_.size() >= kMaxQueuedMessages ||
            queued_bytes_ + frame.size() > kMaxQueuedBytes) {
            Close();
            return;
        }
        queued_bytes_ += frame.size();
        writes_.push_back(std::move(frame));
        if (writes_.size() == 1)
            Write();
    }

private:
    void ReadLength() {
        auto self = shared_from_this();
        asio::async_read(socket_, asio::buffer(length_), [self](Error error, size_t) {
            if (error || self->dead_) {
                self->Close();
                return;
            }
            const uint32_t size = (static_cast<uint32_t>(self->length_[0]) << 24U) |
                                  (static_cast<uint32_t>(self->length_[1]) << 16U) |
                                  (static_cast<uint32_t>(self->length_[2]) << 8U) |
                                  self->length_[3];
            if (size < kFrameHeaderSize || size > kFrameHeaderSize + kMaxPayload) {
                self->Close();
                return;
            }
            self->body_.resize(size - 4U);
            self->ReadBody();
        });
    }
    void ReadBody() {
        auto self = shared_from_this();
        asio::async_read(socket_, asio::buffer(body_), [self](Error error, size_t) {
            if (error || self->dead_) {
                self->Close();
                return;
            }
            auto frame = DecodeFrame(self->body_.data(), self->body_.size());
            protocol::Message message;
            if (!frame ||
                !message.ParseFromArray(frame.value().payload.data(),
                                        static_cast<int>(frame.value().payload.size())) ||
                message.seq_num() != frame.value().seq_num ||
                static_cast<int>(message.type()) != static_cast<int>(frame.value().type)) {
                self->Close();
                return;
            }
            if (message.type() == protocol::HEARTBEAT && message.has_heartbeat()) {
                static const std::regex uuid4("[0-9a-fA-F]{8}-[0-9a-fA-F]{4}-4[0-9a-fA-F]{3}-["
                                              "89aAbB][0-9a-fA-F]{3}-[0-9a-fA-F]{12}");
                if (!message.ts_us() || !std::regex_match(message.id(), uuid4)) {
                    self->Close();
                    return;
                }
                self->last_received_ = MonotonicUs();
            }
            self->handler_(std::move(message), static_cast<uint16_t>(frame.value().type));
            if (!self->dead_)
                self->ReadLength();
        });
    }
    void Write() {
        auto self = shared_from_this();
        asio::async_write(socket_, asio::buffer(writes_.front()), [self](Error error, size_t) {
            if (error || self->dead_) {
                self->Close();
                return;
            }
            self->queued_bytes_ -= self->writes_.front().size();
            self->writes_.pop_front();
            if (!self->writes_.empty())
                self->Write();
        });
    }
    tcp::socket socket_;
    Handler handler_;
    std::function<void()> closed_;
    std::array<uint8_t, 4> length_{};
    std::vector<uint8_t> body_;
    std::deque<std::vector<uint8_t>> writes_;
    size_t queued_bytes_ = 0;
    uint16_t sequence_ = 0;
    uint64_t last_received_;
    bool dead_ = false;
};

struct WssAddress {
    std::string host, port, target;
};
Result<WssAddress> ParseWss(const std::string& url) {
    if (url.rfind("wss://", 0) != 0 || url.find_first_of("\r\n\t #?@") != std::string::npos)
        return Result<WssAddress>::Err(ErrorCode::EInvalidConfig);
    const auto slash = url.find('/', 6);
    const auto authority =
        url.substr(6, slash == std::string::npos ? std::string::npos : slash - 6);
    WssAddress out;
    out.target = slash == std::string::npos ? "/" : url.substr(slash);
    out.port = "443";
    const auto colon = authority.rfind(':');
    out.host = colon == std::string::npos ? authority : authority.substr(0, colon);
    if (colon != std::string::npos)
        out.port = authority.substr(colon + 1);
    if (out.host.empty() || out.port.empty() ||
        out.port.find_first_not_of("0123456789") != std::string::npos)
        return Result<WssAddress>::Err(ErrorCode::EInvalidConfig);
    try {
        const auto number = std::stoul(out.port);
        if (!number || number > 65535)
            return Result<WssAddress>::Err(ErrorCode::EInvalidConfig);
    } catch (const std::exception&) {
        return Result<WssAddress>::Err(ErrorCode::EInvalidConfig);
    }
    return Result<WssAddress>::Ok(std::move(out));
}
class CloudSession : public std::enable_shared_from_this<CloudSession> {
public:
    CloudSession(asio::io_context& io, ssl::context& tls, WssAddress address,
                 std::function<void(std::string, bool)> handler, std::function<void()> closed)
        : resolver_(io), ws_(io, tls), address_(std::move(address)), handler_(std::move(handler)),
          closed_(std::move(closed)) {}
    void Start() {
        auto self = shared_from_this();
        resolver_.async_resolve(
            address_.host, address_.port, [self](Error error, tcp::resolver::results_type results) {
                if (error || self->dead_) {
                    self->Close();
                    return;
                }
                beast::get_lowest_layer(self->ws_).expires_after(std::chrono::seconds(10));
                beast::get_lowest_layer(self->ws_).async_connect(
                    results, [self](Error connect_error, const tcp::endpoint&) {
                        if (connect_error || self->dead_) {
                            self->Close();
                            return;
                        }
                        if (!SSL_set_tlsext_host_name(self->ws_.next_layer().native_handle(),
                                                      self->address_.host.c_str())) {
                            self->Close();
                            return;
                        }
                        self->ws_.next_layer().set_verify_mode(ssl::verify_peer);
                        self->ws_.next_layer().set_verify_callback(
                            ssl::host_name_verification(self->address_.host));
                        beast::get_lowest_layer(self->ws_).expires_after(std::chrono::seconds(10));
                        self->ws_.next_layer().async_handshake(
                            ssl::stream_base::client, [self](Error tls_error) {
                                if (tls_error || self->dead_) {
                                    self->Close();
                                    return;
                                }
                                beast::get_lowest_layer(self->ws_).expires_never();
                                auto options = websocket::stream_base::timeout::suggested(
                                    beast::role_type::client);
                                options.handshake_timeout = std::chrono::seconds(10);
                                options.idle_timeout = std::chrono::seconds(30);
                                options.keep_alive_pings = true;
                                self->ws_.set_option(options);
                                self->ws_.read_message_max(kMaxPayload);
                                self->ws_.text(true);
                                self->ws_.async_handshake(
                                    self->address_.host + ":" + self->address_.port,
                                    self->address_.target, [self](Error ws_error) {
                                        if (ws_error || self->dead_) {
                                            self->Close();
                                            return;
                                        }
                                        self->ready_ = true;
                                        self->last_received_ = MonotonicUs();
                                        self->handler_("", true);
                                        self->Read();
                                    });
                            });
                    });
            });
    }
    void Close() {
        if (dead_)
            return;
        dead_ = true;
        ready_ = false;
        resolver_.cancel();
        Error error;
        beast::get_lowest_layer(ws_).socket().cancel(error);
        beast::get_lowest_layer(ws_).socket().close(error);
        closed_();
    }
    void HeartbeatReceived() { last_received_ = MonotonicUs(); }
    bool Ready() const { return ready_ && !dead_; }
    uint64_t LastReceived() const { return last_received_; }
    void Send(std::string text) {
        if (!Ready())
            return;
        if (writes_.size() >= kMaxQueuedMessages || queued_bytes_ + text.size() > kMaxQueuedBytes) {
            Close();
            return;
        }
        queued_bytes_ += text.size();
        writes_.push_back(std::move(text));
        if (writes_.size() == 1)
            Write();
    }

private:
    void Read() {
        auto self = shared_from_this();
        ws_.async_read(buffer_, [self](Error error, size_t) {
            if (error || self->dead_) {
                self->Close();
                return;
            }
            if (!self->ws_.got_text()) {
                self->Close();
                return;
            }
            const auto text = beast::buffers_to_string(self->buffer_.data());
            self->buffer_.consume(self->buffer_.size());
            self->handler_(text, false);
            if (!self->dead_)
                self->Read();
        });
    }
    void Write() {
        auto self = shared_from_this();
        ws_.async_write(asio::buffer(writes_.front()), [self](Error error, size_t) {
            if (error || self->dead_) {
                self->Close();
                return;
            }
            self->queued_bytes_ -= self->writes_.front().size();
            self->writes_.pop_front();
            if (!self->writes_.empty())
                self->Write();
        });
    }
    tcp::resolver resolver_;
    websocket::stream<beast::ssl_stream<beast::tcp_stream>> ws_;
    WssAddress address_;
    std::function<void(std::string, bool)> handler_;
    std::function<void()> closed_;
    beast::flat_buffer buffer_;
    std::deque<std::string> writes_;
    size_t queued_bytes_ = 0;
    uint64_t last_received_ = 0;
    bool dead_ = false, ready_ = false;
};

class Runtime {
public:
    Runtime(const DeviceConfig& cfg, std::atomic<bool>& running, TrustedKeys keys, RuntimeHooks hooks)
        : cfg_(cfg), running_(running), store_(cfg.replay_state_file,cfg.replay_max_bytes),
          processor_(cfg.device_id, keys, clock_, hooks.replay_store ? *hooks.replay_store : store_, cfg.driver_max_pending,
                     cfg.replay_max_records, cfg.replay_max_bytes, cfg.replay_expiry_skew_ms,
                     cfg.timeout_max_ms, cfg.future_skew_ms),
          safety_journal_(
              (std::filesystem::path(cfg.storage.data_root) / "core-safety-events.jsonl").string(),
              cfg.storage.log_max_bytes, cfg.storage.log_retention_days, cfg.storage.log_archive_max_bytes),
          stop_keys_(std::move(keys)), hooks_(hooks), acceptor_(io_), timer_(io_), tls_(ssl::context::tls_client),
          ipc_(cfg.ipc.command_endpoint, cfg.ipc.state_endpoint), state_refresh_(cfg) {}
    ~Runtime() {
        persistence_.Stop();
        if (video_)
            zmq_close(video_);
        if (video_context_)
            zmq_ctx_term(video_context_);
        if (audit_fd_ >= 0)
            ::close(audit_fd_);
    }
    int Run() {
        (void)persistence_.Submit(4096, [this]() -> PersistenceWorker::Completion {
            (void)processor_
                .Open();  // Poison ordinary admission; authenticated STOP stays available.
            // File logging only below the configured data mount; no command contents/private
            // material.
            const auto log_path = std::filesystem::path(cfg_.storage.data_root) / "core-events.log";
            audit_fd_ = ::open(log_path.c_str(),
                               O_WRONLY | O_APPEND | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600);
            struct stat log_stat {};
            if (audit_fd_ < 0 || ::fstat(audit_fd_, &log_stat) != 0 || !S_ISREG(log_stat.st_mode) ||
                log_stat.st_uid != ::geteuid() || log_stat.st_nlink != 1 ||
                ::fchmod(audit_fd_, 0600) != 0)
                log_healthy_ = false;
            WriteAudit("core_start");
            (void)safety_journal_
                .Open();  // Fail ordinary commands closed without losing STOP ingress.
            Error error;
            if (!cfg_.server_url.empty()) {
                auto key = hooks_.load_fixture_device_key
                               ? hooks_.load_fixture_device_key(cfg_.device_key_file)
                               : LoadDeviceKey(cfg_.device_key_file);
                const bool valid_key = key.ok();
                key.value().Clear(); // Preflight is complete; erase before URL parsing or audit IO.
                auto cloud_address = ParseWss(cfg_.server_url);
                if (!valid_key || !cloud_address)
                    WriteAudit("cloud_disabled_invalid_local_key_or_url");
                else {
                    address_ = cloud_address.value();
                    cloud_enabled_ = true;
                    if (SSL_CTX_set_min_proto_version(tls_.native_handle(), TLS1_3_VERSION) != 1 ||
                        SSL_CTX_set_max_proto_version(tls_.native_handle(), TLS1_3_VERSION) != 1) {
                        WriteAudit("cloud_disabled_tls13_unavailable");
                        cloud_enabled_ = false;
                    }
                    if (cfg_.server_ca_file.empty())
                        tls_.set_default_verify_paths(error);
                    else
                        tls_.load_verify_file(cfg_.server_ca_file, error);
                    if (error) {
                        WriteAudit("cloud_disabled_invalid_ca");
                        cloud_enabled_ = false;
                    }
                }
            }
            const bool ready = UpdateIoHealth();
            return [this, ready] {
                ready_ = ready;
                cloud_setup_done_ = true;
            };
        });
        Error error;
        auto address = asio::ip::make_address(cfg_.listen_address, error);
        if (error)
            return 2;
        tcp::endpoint endpoint(address, cfg_.listen_port);
        acceptor_.open(endpoint.protocol(), error);
        if (error)
            return 2;
        acceptor_.set_option(tcp::acceptor::reuse_address(true), error);
        if (error)
            return 2;
        acceptor_.bind(endpoint, error);
        if (error)
            return 2;
        acceptor_.listen(1, error);
        if (error)
            return 2;
        if (!OpenVideo())
            return 2;
        boot_ = NewUuidV4();
        started_ = clock_.MonoUs();
        Accept();
        Tick();
        io_.run();
        persistence_.Stop();
        return processor_.Healthy() && safety_journal_.Healthy() ? 0 : 1;
    }

private:
    struct Route {
        Channel channel;
        std::string request_id;
        uint16_t direct_sequence = 0;
        std::string target_id;
        bool stop = false, ack_sent = false;
        uint64_t direct_generation = 0;
        bool clear = false;
        uint64_t stop_fence = 0, clear_deadline = 0;
        std::string clear_rt_boot;
    };
    bool UpdateIoHealth() { // Persistence owner only; network reads only the atomic latch.
        const bool healthy=processor_.Healthy() && safety_journal_.Healthy() && log_healthy_;
        if(!healthy)io_healthy_.store(false,std::memory_order_release);
        return healthy;
    }
    void Audit(const char* event) {
        const std::string text=event;
        if(!persistence_.Submit(text.size()+64,[this,text]() -> PersistenceWorker::Completion {
            WriteAudit(text.c_str());UpdateIoHealth();return {};
        })) poisoned_=true;
    }
    void WriteAudit(const char* event) {
        const auto path = cfg_.storage.data_root + "/core-events.log";
        const auto rotated = RotateLog(path, cfg_.storage.log_max_bytes, cfg_.storage.log_retention_days,
                                       cfg_.storage.log_archive_max_bytes, false);
        if (!rotated.ok()) log_healthy_ = false;
        struct stat current{}, opened{};
        if (audit_fd_ >= 0 && ::lstat(path.c_str(), &current) == 0 && ::fstat(audit_fd_,&opened)==0 &&
            current.st_ino != opened.st_ino) {
            ::close(audit_fd_);
            audit_fd_ = ::open(path.c_str(),O_WRONLY|O_APPEND|O_CLOEXEC|O_NOFOLLOW);
        }
        const auto line = FormatRfc3339(clock_.WallUs()) + " " + event + "\n";
        if (audit_fd_ >= 0)
            if (::write(audit_fd_, line.data(), line.size()) != static_cast<ssize_t>(line.size())) log_healthy_ = false;
    }
    bool OpenVideo() {
        // Private IPC directory ownership/mode is shared with the transport implementation.
        if (!middleware::IsPrivateIpcEndpoint(cfg_.ipc.video_endpoint))
            return false;
        video_context_ = zmq_ctx_new();
        if (!video_context_)
            return false;
        video_ = zmq_socket(video_context_, ZMQ_PULL);
        if (!video_)
            return false;
        const int linger = 0, hwm = 4;
        zmq_setsockopt(video_, ZMQ_LINGER, &linger, sizeof(linger));
        zmq_setsockopt(video_, ZMQ_RCVHWM, &hwm, sizeof(hwm));
        if (zmq_bind(video_, cfg_.ipc.video_endpoint.c_str()) != 0)
            return false;
        const auto path = cfg_.ipc.video_endpoint.substr(6);
        if (::chmod(path.c_str(), 0600) != 0)
            return false;
        return true;
    }
    void Accept() {
        acceptor_.async_accept([this](Error error, tcp::socket socket) {
            Error peer_error;
            const auto peer = socket.remote_endpoint(peer_error);
            const bool allowed = !peer_error && peer.address().is_v4() &&
                std::find(cfg_.direct_allowed_peers.begin(), cfg_.direct_allowed_peers.end(),
                          peer.address().to_string()) != cfg_.direct_allowed_peers.end();
            if (!error && allowed) {
                const auto now = clock_.MonoUs();
                if (direct_ && now >= direct_->LastReceived() &&
                    now - direct_->LastReceived() >=
                        static_cast<uint64_t>(cfg_.direct_takeover_idle_ms) * 1000U) {
                    auto old = direct_;
                    old->Close(); // Retire old routes as Unknown before installing a new source.
                }
                if (!direct_) {
                    const auto generation = ++direct_generation_;
                    auto session = std::make_shared<DirectSession>(
                        std::move(socket),
                        [this, generation](protocol::Message message, uint16_t type) {
                            if (generation == direct_generation_)
                                OnDirect(std::move(message), type);
                        },
                        [this, generation] {
                            if (generation != direct_generation_) return;
                            direct_.reset();
                            ChannelLost(Channel::Direct);
                            Audit("direct_offline");
                        });
                    direct_ = session;
                    Audit("direct_online");
                    session->Start();
                }
            }
            // A rejected socket never creates a session, consumes the direct slot, or evicts it.
            if (socket.is_open()) {
                Error ignored;
                socket.close(ignored);
            }
            if (running_.load()) Accept();
        });
    }
    void OnDirect(protocol::Message message, uint16_t type) {
        if (message.type() == protocol::HEARTBEAT && message.has_heartbeat())
            return;
        // Tunnel provenance is checked before decoding into an ordinary direct command.
        // This runtime has no general tunnel dispatcher; never erase the outer transport.
        if (type == protocol::TUNNEL_DATA && message.type() == protocol::TUNNEL_DATA &&
            message.has_tunnel_data()) {
            const auto& payload = message.tunnel_data().payload();
            // Reject the transport before envelope normalization. Even a forged
            // inner ESTOP wrapper cannot turn a clear into a stop exception.
            if (protocol::IsStrictJson(payload)) {
                const auto inner = Json::parse(payload);
                if (inner.is_object() && inner.contains("payload") && inner["payload"].is_object() &&
                    inner["payload"].value("command_type", Json()) == "estop.clear") {
                    auto original = NewMessage(protocol::COMMAND, clock_);
                    original.set_seq_num(message.seq_num());
                    const auto id = inner["payload"].find("command_id");
                    if (id != inner["payload"].end() && id->is_string() &&
                        id->get_ref<const std::string&>().size() <= 128)
                        original.mutable_command()->set_command_id(id->get<std::string>());
                    RejectRaw(original, Channel::Direct, ErrorCode::ECommandRejected);
                    Audit("estop_clear_tunnel_forbidden_requires_path_a");
                    return;
                }
            }
        }
        auto command = DecodeCommandMessage(message, type);
        if (!command) {
            RejectRaw(message, Channel::Direct, ErrorCode::EInvalidRequest);
            return;
        }
        OnCommand(command.value(), message, Channel::Direct);
    }
    void RejectRaw(const protocol::Message& input, Channel channel, ErrorCode code) {
        auto ack = NewMessage(protocol::COMMAND_ACK, clock_);
        auto* payload = ack.mutable_command_ack();
        payload->set_command_id(input.has_command() ? input.command().command_id()
                                : input.has_estop() ? input.estop().command().command_id()
                                                    : "");
        payload->set_accepted(false);
        payload->set_error_code(ToString(code));
        Send(channel, ack,
             channel == Channel::Direct
                 ? std::optional<uint16_t>(static_cast<uint16_t>(input.seq_num()))
                 : std::nullopt);
    }
    void Send(Channel channel, const protocol::Message& message,
              std::optional<uint16_t> sequence = std::nullopt) {
        if (channel == Channel::Direct) {
            auto session = direct_;
            if (session)
                session->Send(message, sequence);
        } else if (cloud_ && authenticated_) {
            auto text = EncodeCloudMessage(message, clock_);
            if (text)
                cloud_->Send(text.value());
        }
    }
    void SendRoute(const Route& route, const protocol::Message& message) {
        if (route.channel == Channel::Direct &&
            (!direct_ || route.direct_generation != direct_generation_)) return;
        Send(route.channel, message, route.direct_sequence);
    }
    struct WaitingAdmission {
        protocol::Message original;
        Channel channel;
        uint64_t deadline;
        std::string boot;
        uint64_t direct_generation;
    };
    void OnCommand(const protocol::SignedCommand& signed_command, const protocol::Message& original,
                   Channel channel) {
        const bool stop = signed_command.command.command_type == "estop" ||
                          signed_command.command.command_type == "motion.stop";
        if (stop) {
            const auto valid = ValidateStopCommand(cfg_.device_id, stop_keys_, signed_command);
            if (!valid.ok()) {
                RejectRaw(original, channel, valid.code());
                return;
            }
            auto& observed = observed_stop_seq_[signed_command.command.key_id];
            observed =
                std::max<uint64_t>(observed, std::stoull(signed_command.command.command_seq));
            Dispatch(signed_command, original, channel, clock_.MonoUs() + 500000, true);
            return;
        }
        if (signed_command.command.command_type == "estop.clear" && channel != Channel::Direct) {
            RejectRaw(original, channel, ErrorCode::ECommandRejected);
            Audit("estop_clear_requires_direct_path_a");
            return;
        }
        if (boundary_latched_ && signed_command.command.command_type != "estop.clear") {
            RejectRaw(original, channel, ErrorCode::ECommandRejected);
            Audit("急停锁存中");
            return;
        }
        if (!ready_ || poisoned_ || persistence_.Failed() || !io_healthy_.load(std::memory_order_acquire)) {
            RejectRaw(original, channel, ErrorCode::EInternal);
            return;
        }
        const auto observed = observed_stop_seq_.find(signed_command.command.key_id);
        if (observed != observed_stop_seq_.end() &&
            std::stoull(signed_command.command.command_seq) <= observed->second) {
            RejectRaw(original, channel, ErrorCode::ECommandRejected);
            return;
        }
        const auto bounds = security::ValidateOrdinaryCommandTimeBounds(
            signed_command.command, static_cast<int64_t>(clock_.WallUs() / 1000U),
            cfg_.timeout_max_ms, cfg_.future_skew_ms);
        if (!bounds.ok()) {
            RejectRaw(original, channel, bounds.code());
            return;
        }
        const auto stamp = ParseTimestampUs(signed_command.command.ts);
        const auto duration = static_cast<uint64_t>(signed_command.command.timeout_ms) * 1000U;
        const auto wall = clock_.WallUs(), now = clock_.MonoUs();
        if (!stamp || stamp.value() > UINT64_MAX - duration) {
            RejectRaw(original, channel, ErrorCode::EInvalidRequest);
            return;
        }
        const auto expiry = stamp.value() + duration;
        if (wall >= expiry) {
            RejectRaw(original, channel, ErrorCode::ECommandTimeout);
            return;
        }
        if (waiting_.size() >= 128) {
            RejectRaw(original, channel, ErrorCode::EDeviceBusy);
            return;
        }
        const auto token = ++admission_token_;
        waiting_[token] = {original, channel, now + std::min(expiry - wall, duration), observed_rt_boot_, direct_generation_};
        const bool direct = static_cast<bool>(direct_);
        const bool queued = persistence_.Submit(
            original.ByteSizeLong() + 1024,
            [this, signed_command, channel, direct, token]() -> PersistenceWorker::Completion {
                processor_.SetDirectOnline(direct);
                Admission admitted;
                if (!safety_journal_.Healthy() || !log_healthy_) {
                    admitted.ack = NewMessage(protocol::COMMAND_ACK, clock_);
                    admitted.ack.mutable_command_ack()->set_command_id(
                        signed_command.command.command_id);
                    admitted.ack.mutable_command_ack()->set_error_code("EINTERNAL");
                } else
                    admitted = processor_.Admit(signed_command, channel);
                const bool healthy = UpdateIoHealth();
                return [this, token, signed_command, admitted = std::move(admitted), healthy]() {
                    if (!healthy)
                        ready_ = false;
                    auto found = waiting_.find(token);
                    if (found == waiting_.end()) {
                        if (admitted.dispatch)
                            QueueUnknown(signed_command.command.command_id,
                                         ErrorCode::ECommandTimeout);
                        return;
                    }
                    const auto context = std::move(found->second);
                    waiting_.erase(found);
                    if (context.channel == Channel::Direct &&
                        (!direct_ || context.direct_generation != direct_generation_)) {
                        if (admitted.dispatch)
                            QueueUnknown(signed_command.command.command_id, ErrorCode::EDeviceOffline);
                        return;
                    }
                    if (clock_.MonoUs() >= context.deadline || !ready_ || poisoned_ ||
                        persistence_.Failed() || !io_healthy_.load(std::memory_order_acquire)) {
                        const auto failure=clock_.MonoUs()>=context.deadline ? ErrorCode::ECommandTimeout : ErrorCode::EInternal;
                        RejectRaw(context.original, context.channel, failure);
                        if (admitted.dispatch)
                            QueueUnknown(signed_command.command.command_id,
                                         ErrorCode::ECommandTimeout);
                        return;
                    }
                    const auto observed = observed_stop_seq_.find(signed_command.command.key_id);
                    if (admitted.dispatch && observed != observed_stop_seq_.end() &&
                        std::stoull(signed_command.command.command_seq) <= observed->second) {
                        RejectRaw(context.original, context.channel, ErrorCode::ECommandRejected);
                        QueueUnknown(signed_command.command.command_id,
                                     ErrorCode::ECommandRejected);
                        return;
                    }
                    if (!admitted.dispatch) {
                        const auto route = routes_.find(signed_command.command.command_id);
                        if (admitted.ack.command_ack().accepted() && !admitted.has_saved_result &&
                            route != routes_.end() && !route->second.ack_sent) {
                            route->second.channel = context.channel;
                            route->second.direct_generation = context.direct_generation;
                            route->second.direct_sequence =
                                static_cast<uint16_t>(context.original.seq_num());
                        } else
                            Send(context.channel, admitted.ack,
                                 static_cast<uint16_t>(context.original.seq_num()));
                        if (admitted.latch_rejection)
                            Audit("急停锁存中");
                        if (admitted.has_saved_result)
                            Send(context.channel, admitted.saved_result,
                                 static_cast<uint16_t>(context.original.seq_num()));
                        return;
                    }
                    if (context.channel == Channel::Relay && direct_) {
                        RejectRaw(context.original, context.channel,
                                  ErrorCode::EBusyLocalAuthority);
                        QueueUnknown(signed_command.command.command_id,
                                     ErrorCode::EBusyLocalAuthority);
                        return;
                    }
                    const auto current = ValidateOrdinaryDispatch(
                        signed_command.command, status_, last_state_, clock_, context.boot,
                        cfg_.timeout_max_ms, cfg_.future_skew_ms);
                    const bool channel_live = context.channel == Channel::Direct
                                                  ? static_cast<bool>(direct_)
                                                  : (cloud_ && authenticated_);
                    const auto error = (boundary_latched_ && signed_command.command.command_type != "estop.clear") || observed_rt_boot_ != context.boot
                                           ? ErrorCode::ECommandRejected
                                       : !channel_live ? ErrorCode::EDeviceOffline
                                                       : current.code();
                    if (error != ErrorCode::Ok) {
                        RejectRaw(context.original, context.channel, error);
                        if (boundary_latched_)
                            Audit("急停锁存中");
                        QueueUnknown(signed_command.command.command_id, error);
                        return;
                    }
                    Dispatch(signed_command, context.original, context.channel,
                             std::min(context.deadline, admitted.deadline_mono_us), false);
                };
            });
        if (!queued) {
            waiting_.erase(token);
            RejectRaw(original, channel, ErrorCode::EDeviceBusy);
        }
    }
    void Dispatch(const protocol::SignedCommand& command, const protocol::Message& original,
                  Channel channel, uint64_t deadline, bool stop) {
        const auto request_id = NewUuidV4();
        Route context{
            channel,
            request_id,
            static_cast<uint16_t>(original.seq_num()),
            command.command.params.count("target_id") ? command.command.params.at("target_id") : "",
            stop,
            false,
            direct_generation_};
        context.clear = command.command.command_type == "estop.clear";
        context.stop_fence = clear_stop_fence_;
        context.clear_deadline = deadline;
        context.clear_rt_boot = observed_rt_boot_;
        if (!stop)
            routes_[command.command.command_id] = context;
        ipc::Request request;
        request.set_request_id(request_id);
        request.set_channel(channel == Channel::Direct ? ipc::DIRECT : ipc::RELAY);
        *request.mutable_message() = original;
        request.set_deadline_mono_us(deadline);
        if (stop) {
            ++clear_stop_fence_;
            authorized_clear_boot_.clear();
            authorized_clear_seq_ = 0;
            for (auto it = waiting_.begin(); it != waiting_.end();) {
                const auto& params = it->second.original.command().params();
                const bool same_target =
                    command.command.params.count("target_id") && params.count("target_id") &&
                    params.at("target_id") == command.command.params.at("target_id");
                if (command.estop || same_target) {
                    RejectRaw(it->second.original, it->second.channel, ErrorCode::ECommandRejected);
                    it = waiting_.erase(it);
                } else
                    ++it;
            }
        }
        // Retire the prior attempt even when this send fails: its buffered result
        // must never confirm a fresh same-ID STOP attempt after latch clear.
        if(stop)stop_routes_.RetireCommand(command.command.command_id);
        const auto sent = ipc_.Send(request);
        if (!sent) {
            if (stop)
                RejectRaw(original, channel, sent.code());
            else
                FinishUnknown(command.command.command_id, sent.code());
            return;
        }
        if (stop) {
            stop_routes_.Insert(request_id, command.command.command_id, std::move(context),
                                clock_.MonoUs(), [this](const auto& lost) { LostStop(lost); });
            if (!persistence_.Submit(original.ByteSizeLong() + 1024,
                                     [this, command]() -> PersistenceWorker::Completion {
                                         processor_.NoteStopDispatched(command);
                                         const bool healthy = UpdateIoHealth();
                                         return [this, healthy] {
                                             if (!healthy)
                                                 ready_ = false;
                                         };
                                     }))
                poisoned_ = true;
        }
    }
    void QueueUnknown(const std::string& id, ErrorCode code) {
        if (!persistence_.Submit(256, [this, id, code]() -> PersistenceWorker::Completion {
                (void)processor_.MarkUnknown(id, code);
                UpdateIoHealth();
                return {};
            }))
            poisoned_ = true;
    }
    void LostStop(const StopCorrelations<Route>::Entry& lost) {
        const auto& route = lost.context;
        if (!route.ack_sent) {
            auto ack = NewMessage(protocol::COMMAND_ACK, clock_);
            ack.mutable_command_ack()->set_command_id(lost.command_id);
            ack.mutable_command_ack()->set_accepted(
                true);  // Safely dispatched; result tracking was lost.
            SendRoute(route, ack);
        }
        auto message = NewMessage(protocol::COMMAND_RESULT, clock_);
        auto* result = message.mutable_command_result();
        result->set_command_id(lost.command_id);
        result->set_success(false);
        result->set_error_code("EINTERNAL");
        (*result->mutable_data())["execution_state"] = "unknown";
        (*result->mutable_data())["completion_basis"] = "unconfirmed";
        if (!route.target_id.empty())
            (*result->mutable_data())["target_id"] = route.target_id;
        SendRoute(route, message);
    }
    void FinishUnknown(const std::string& id, ErrorCode code) {
        const auto found = routes_.find(id);
        if (found == routes_.end())
            return;
        const auto route = found->second;
        routes_.erase(found);
        if (!route.ack_sent) {
            auto ack = NewMessage(protocol::COMMAND_ACK, clock_);
            ack.mutable_command_ack()->set_command_id(id);
            ack.mutable_command_ack()->set_accepted(false);
            ack.mutable_command_ack()->set_error_code(ToString(code));
            SendRoute(route, ack);
            QueueUnknown(id, code);
            return;
        }
        if (!persistence_.Submit(256, [this, id, code, route]() -> PersistenceWorker::Completion {
                auto result = processor_.MarkUnknown(id, code);UpdateIoHealth();
                return [this, route, result] {
                    if (result)
                        SendRoute(route, result.value());
                };
            }))
            poisoned_ = true;
    }
    void ChannelLost(Channel channel) {
        // Persistence can finish later; removing its source token prevents any delayed dispatch.
        for (auto it = waiting_.begin(); it != waiting_.end();) {
            if (it->second.channel == channel) it = waiting_.erase(it);
            else ++it;
        }
        std::vector<std::string> affected;
        for (const auto& [id, route] : routes_)
            if (route.channel == channel)
                affected.push_back(id);
        for (const auto& id : affected) FinishUnknown(id, ErrorCode::EDeviceOffline);
    }
    void StartCloud() {
        ++cloud_generation_;
        cloud_ = std::make_shared<CloudSession>(
            io_, tls_, address_,
            [this](std::string text, bool connected) { OnCloud(text, connected); },
            [this] {
                cloud_.reset();
                authenticated_ = false;
                sent_auth_ = false;
                auth_pending_ = false;
                ChannelLost(Channel::Relay);
                reconnect_at_ = clock_.MonoUs() + static_cast<uint64_t>(backoff_ms_) * 1000U;
                backoff_ms_ = std::min<uint32_t>(backoff_ms_ * 2U, 30000U);
                Audit("cloud_offline");
            });
        cloud_->Start();
    }
    std::string Envelope(const char* type, Json payload) {
        return Json{{"type", type},
                    {"id", NewUuidV4()},
                    {"ts", FormatRfc3339(clock_.WallUs())},
                    {"payload", payload}}
            .dump();
    }
    void OnCloud(const std::string& text, bool connected) {
        if (connected) {
            cloud_->Send(
                Envelope("hello", {{"device_id", cfg_.device_id}, {"protocol_version", "1.0"}}));
            return;
        }
        if (!protocol::IsStrictJson(text)) {
            cloud_->Close();
            return;
        }
        try {
            const auto envelope = Json::parse(text);
            static const std::regex uuid4("[0-9a-fA-F]{8}-[0-9a-fA-F]{4}-4[0-9a-fA-F]{3}-[89aAbB]["
                                          "0-9a-fA-F]{3}-[0-9a-fA-F]{12}");
            if (!envelope.is_object() || envelope.size() != 4 || !envelope.at("type").is_string() ||
                !envelope.at("id").is_string() ||
                !std::regex_match(envelope.at("id").get<std::string>(), uuid4) ||
                !envelope.at("ts").is_string() ||
                !security::IsValidTimestamp(envelope.at("ts").get<std::string>()) ||
                !envelope.at("payload").is_object()) {
                cloud_->Close();
                return;
            }
            const auto type = envelope.at("type").get<std::string>();
            const auto& payload = envelope.at("payload");
            if (type == "challenge" && !sent_auth_ && !authenticated_ && !auth_pending_) {
                if (payload.size() != 2 || !payload.at("nonce").is_string() ||
                    !payload.at("ts").is_string()) {
                    cloud_->Close();
                    return;
                }
                auto nonce = security::DecodeBase64(payload.at("nonce").get<std::string>());
                const auto timestamp = payload.at("ts").get<std::string>();
                if (!nonce) {
                    cloud_->Close();
                    return;
                }
                auto input =
                    security::AuthenticationInput(cfg_.device_id, nonce.value(), timestamp);
                if (!input) {
                    cloud_->Close();
                    return;
                }
                const auto generation = cloud_generation_;
                const auto nonce_text = payload.at("nonce").get<std::string>();
                auth_pending_ = true;
                if (!persistence_.Submit(1024, [this, generation, nonce_text, timestamp,
                                                input = std::move(input.value())]() -> PersistenceWorker::Completion {
                        auto key = hooks_.load_fixture_device_key
                                       ? hooks_.load_fixture_device_key(cfg_.device_key_file)
                                       : LoadDeviceKey(cfg_.device_key_file);
                        auto signature = key ? security::SignEd25519(key.value().Bytes(), input)
                                             : Result<std::vector<uint8_t>>::Err(key.code());
                        // Erase immediately after this one use; neither callback nor Runtime owns key bytes.
                        key.value().Clear();
                        return [this, generation, nonce_text, timestamp,
                                signature = std::move(signature)] {
                            if (!cloud_ || generation != cloud_generation_ || !auth_pending_) return;
                            auth_pending_ = false;
                            if (!signature) { cloud_->Close(); return; }
                            sent_auth_ = true;
                            cloud_->Send(Envelope("auth", {{"device_id", cfg_.device_id},
                                                          {"nonce", nonce_text}, {"ts", timestamp},
                                                          {"sig", security::EncodeBase64(signature.value())}}));
                        };
                    })) {
                    auth_pending_ = false;
                    cloud_->Close();
                }
            } else if (type == "auth_ok" && sent_auth_ && !authenticated_) {
                if (!payload.contains("session_id") || !payload.at("session_id").is_string() ||
                    payload.at("session_id").get<std::string>().empty()) {
                    cloud_->Close();
                    return;
                }
                authenticated_ = true;
                backoff_ms_ = 1000;
                Audit("cloud_authenticated");
            } else if (type == "auth_fail")
                cloud_->Close();
            else if (authenticated_ && (type == "command" || type == "estop")) {
                auto command = protocol::ParseCommandEnvelope(text);
                if (!command) {
                    auto ack = NewMessage(protocol::COMMAND_ACK, clock_);
                    auto id = payload.find("command_id");
                    if (id != payload.end() && id->is_string())
                        ack.mutable_command_ack()->set_command_id(id->get<std::string>());
                    ack.mutable_command_ack()->set_accepted(false);
                    ack.mutable_command_ack()->set_error_code("EINVALID_REQUEST");
                    Send(Channel::Relay, ack);
                    return;
                }
                auto original = EncodeCommandMessage(command.value(), clock_);
                if (!original) {
                    cloud_->Close();
                    return;
                }
                OnCommand(command.value(), original.value(), Channel::Relay);
            } else if (authenticated_ && type == "heartbeat") {
                if (payload.size() != 1 || !payload.contains("sequence") ||
                    !payload.at("sequence").is_number_unsigned() ||
                    payload.at("sequence").get<uint64_t>() > UINT32_MAX) {
                    cloud_->Close();
                    return;
                }
                cloud_->HeartbeatReceived();
                return;
            } else
                cloud_->Close();
        } catch (const Json::exception&) {
            if (cloud_)
                cloud_->Close();
        }
    }
    void ObserveRtStatus(const protocol::StatusReport& report) {
        if (!ValidateStatusMetadata(cfg_.device_id, report, clock_.MonoUs()))
            return;
        if (report.boot_id() == observed_rt_boot_) {
            if (report.sample_seq() > observed_rt_seq_)
                observed_rt_seq_ = report.sample_seq();
            return;
        }
        if (retired_rt_boots_.count(report.boot_id()))
            return;
        if (!observed_rt_boot_.empty()) {
            if (retired_rt_boots_.size() >= 128) {
                poisoned_ = true;
                return;
            }
            retired_rt_boots_.insert(observed_rt_boot_);
        }
        observed_rt_boot_ = report.boot_id();
        observed_rt_seq_ = report.sample_seq();
    }
    void LatchFromReport(const protocol::StatusReport& report) {
        boundary_latched_ = true;
        latch_boot_ = report.boot_id();
        latch_seq_ = report.sample_seq();
        latch_seen_mono_ = clock_.MonoUs();
    }
    void AdoptStatus(const protocol::StatusReport& report) {
        const bool latched = report.mode() == "estop" || report.mode() == "stop_unknown";
        if (boundary_latched_ && !latched) {
            // A delayed mock report cannot erase a newer authoritative latch.
            // A fresh new RT boot or this exact signed-clear commit may establish release.
            const bool signed_clear = report.boot_id() == authorized_clear_boot_ &&
                authorized_clear_seq_ > latch_seq_ && report.sample_seq() >= authorized_clear_seq_ &&
                report.estop_state_known() && !report.estop_latched() &&
                (report.mode() == "mock" || report.mode() == "running");
            if ((!signed_clear && report.boot_id() == latch_boot_) ||
                (!signed_clear && report.received_mono_us() < latch_seen_mono_) ||
                (report.boot_id() == latch_boot_ && report.sample_seq() <= latch_seq_)) return;
        }
        status_ = report;
        last_state_ = report.received_mono_us();
        if (latched)
            LatchFromReport(report);
        else
            boundary_latched_ = false;
    }
    void ConsumeState(const ipc::State& state, const std::string& refresh_token = {}) {
        if (state.message().type() != protocol::STATUS_REPORT || !state.message().has_status() ||
            state.message().status().device_id() != cfg_.device_id) {
            state_refresh_.Complete(refresh_token, clock_.MonoUs(), false);
            return;
        }
        ObserveRtStatus(state.message().status());
        if (!persistence_.Submit(
                state.ByteSizeLong() + 1024, [this, state, refresh_token]() -> PersistenceWorker::Completion {
                    const auto report = state.message().status();
                    const bool accepted = processor_.SetStatus(report);
                    if (hooks_.before_safety_persist)
                        hooks_.before_safety_persist(hooks_.context);
                    const auto receipt = safety_journal_.Consume(
                        report.boot_id(), state.safety_events(), state.safety_event_seq());
                    UpdateIoHealth();
                    return [this, accepted, report, receipt, refresh_token] {
                        if (accepted)
                            AdoptStatus(report);
                        if (!receipt) {
                            ready_ = false;
                            state_refresh_.Complete(refresh_token, clock_.MonoUs(), false);
                            return;
                        }
                        if (status_.boot_id() != report.boot_id()) {
                            state_refresh_.Complete(refresh_token, clock_.MonoUs(), false);
                            return;
                        }
                        const bool advanced =
                            safety_boot_ != report.boot_id() || receipt.value() > safety_ack_;
                        safety_boot_ = report.boot_id();
                        safety_ack_ = receipt.value();
                        if (advanced)
                            state_refresh_.SafetyAcknowledgmentAdvanced();
                        state_refresh_.Complete(refresh_token, clock_.MonoUs(), accepted);
                    };
                })) {
            // No job was accepted. Only this refresh token may retire; a PUB
            // failure or an unrelated completion must not clear a newer query.
            state_refresh_.Complete(refresh_token, clock_.MonoUs(), false);
            /* State is retained/retried by RT until its durable receipt. */
        }
    }
    void PollIpc() {
        ipc::Reply reply;
        for (size_t i = 0; i < 256 && ipc_.Poll(reply, 0); ++i) {
            const bool refresh = detail::StateRefresh::IsRefresh(reply.request_id()) &&
                                 state_refresh_.Receive(reply.request_id(), clock_.MonoUs());
            if (refresh) {
                if (!reply.has_state()) {
                    state_refresh_.Complete(reply.request_id(), clock_.MonoUs(), false);
                    continue;
                }
            }
            if (reply.has_state()) {
                // Retired/unmatched refresh replies still carry authoritative
                // boots, latches and retained safety events. Process them through
                // the original bounded State path, without owning/clearing the
                // current requested-refresh token. RT retries unacknowledged
                // safety history if this existing worker queue is full.
                ConsumeState(reply.state(), refresh ? reply.request_id() : std::string{});
                if (reply.message().type() == protocol::STATUS_REPORT)
                    continue;
            }
            const auto& message = reply.message();
            if (message.type() == protocol::STATUS_REPORT && message.has_status() &&
                message.status().device_id() == cfg_.device_id) {
                const auto report = message.status();
                ObserveRtStatus(report);
                (void)persistence_.Submit(report.ByteSizeLong() + 256,
                                          [this, report]() -> PersistenceWorker::Completion {
                                              const bool accepted = processor_.SetStatus(report);
                                              return [this, report, accepted] {
                                                  if (accepted)
                                                      AdoptStatus(report);
                                              };
                                          });
                continue;
            }
            const auto id = message.has_command_result() ? message.command_result().command_id()
                            : message.has_command_ack()  ? message.command_ack().command_id()
                                                         : "";
            const bool latch_hint =
                reply.has_state() && reply.state().message().has_status() &&
                reply.state().message().status().device_id() == cfg_.device_id &&
                (reply.state().message().status().mode() == "estop" ||
                 reply.state().message().status().mode() == "stop_unknown");
            if(auto* stop=stop_routes_.Find(reply.request_id())) {
                if(stop->command_id != id) continue;
                if(latch_hint)LatchFromReport(reply.state().message().status());
                if(message.type()==protocol::COMMAND_ACK && message.has_command_ack()) {
                    if(!stop->context.ack_sent)SendRoute(stop->context, message);
                    stop->context.ack_sent=true;
                    if(!message.command_ack().accepted())stop_routes_.Erase(reply.request_id());
                } else if(message.type()==protocol::COMMAND_RESULT && message.has_command_result() && stop->context.ack_sent) {
                    SendRoute(stop->context, message);
                    stop_routes_.Erase(reply.request_id());
                }
                continue;
            }
            const auto route = routes_.find(id);
            if (route == routes_.end() || route->second.request_id != reply.request_id())
                continue;
            auto& active = route->second;
            if(latch_hint)LatchFromReport(reply.state().message().status());
            if (message.type() == protocol::COMMAND_ACK && message.has_command_ack()) {
                if (!active.ack_sent) {
                    SendRoute(active, message);
                    active.ack_sent = true;
                }
                if (!message.command_ack().accepted()) {
                    if(latch_hint)Audit("急停锁存中");
                    else Audit("boundary_command_rejected");
                    QueueUnknown(id, ErrorCode::ECommandRejected);
                    routes_.erase(id);
                }
            } else if (message.type() == protocol::COMMAND_RESULT && message.has_command_result()) {
                // Boundary guarantees ACK precedes RESULT; never invent acceptance from a result.
                if (!active.ack_sent) continue;
                if (active.clear && (active.stop_fence != clear_stop_fence_ ||
                    active.clear_rt_boot != observed_rt_boot_ || clock_.MonoUs() >= active.clear_deadline)) {
                    QueueUnknown(id, ErrorCode::ECommandRejected);
                    routes_.erase(id);
                    continue;
                }
                if (active.clear && message.command_result().success()) {
                    if (!reply.has_state() || !reply.state().message().has_status()) {
                        QueueUnknown(id, ErrorCode::EVerifyFailed); routes_.erase(id); continue;
                    }
                    const auto& clear_report = reply.state().message().status();
                    const auto& data = message.command_result().data();
                    if (data.count("execution_state") && data.at("execution_state") == "confirmed" &&
                        data.count("completion_basis") && data.at("completion_basis") == "feedback_reached" &&
                        ValidateStatusMetadata(cfg_.device_id, clear_report, clock_.MonoUs()) &&
                        clear_report.boot_id() == active.clear_rt_boot &&
                        clear_report.sample_seq() > latch_seq_ &&
                        clear_report.max_age_ms() &&
                        clock_.MonoUs() - clear_report.sample_mono_us() <=
                            static_cast<uint64_t>(clear_report.max_age_ms()) * 1000U &&
                        clear_report.estop_state_known() && !clear_report.estop_latched() &&
                        (clear_report.mode() == "mock" || clear_report.mode() == "running")) {
                        authorized_clear_boot_ = clear_report.boot_id();
                        authorized_clear_seq_ = clear_report.sample_seq();
                    } else {
                        QueueUnknown(id, ErrorCode::EVerifyFailed); routes_.erase(id); continue;
                    }
                }
                if (active.stop) SendRoute(active, message);
                else {
                    const auto route_copy=active;const auto terminal=message.command_result();
                    if(!persistence_.Submit(terminal.ByteSizeLong()+256,[this,route_copy,terminal]() -> PersistenceWorker::Completion {
                        auto result=processor_.Complete(terminal);UpdateIoHealth();
                        return [this,route_copy,result]{if(result)SendRoute(route_copy, result.value());};
                    }))poisoned_=true;
                }
                routes_.erase(id);
            }
        }
        ipc::State state;
        for (size_t i = 0; i < 16 && ipc_.PollState(state, 0); ++i) ConsumeState(state);
        if (video_)
            for (size_t i = 0; i < 4; ++i) {
                zmq_msg_t msg;
                zmq_msg_init(&msg);
                const int size = zmq_msg_recv(&msg, video_, ZMQ_DONTWAIT);
                if (size < 0) {
                    zmq_msg_close(&msg);
                    break;
                }
                protocol::Message message;
                const bool parsed = size <= static_cast<int>(kMaxPayload) &&
                                    message.ParseFromArray(zmq_msg_data(&msg), size);
                zmq_msg_close(&msg);
                if (parsed && message.type() == protocol::STATUS_REPORT && message.has_status() &&
                    message.status().device_id() == cfg_.device_id &&
                    message.status().mode() == "video_catalog_only") {
                    cameras_ = message.status().capabilities();
                    last_video_ = clock_.MonoUs();
                }
            }
    }
    void PublishStatus() {
        auto message = NewMessage(protocol::STATUS_REPORT, clock_);
        auto* report = message.mutable_status();
        *report = status_;
        if (!last_state_) {
            report->set_device_id(cfg_.device_id);
            report->set_boot_id(boot_);
            report->set_sample_seq(++status_sequence_);
            report->set_clock_domain("device_monotonic");
            report->set_schema_version(1);
            report->set_validity(protocol::VALIDITY_MISSING);
            report->set_mode("rt_unavailable");
            report->set_max_age_ms(cfg_.status_interval_ms * 3U);
            report->mutable_capabilities()->set_protocol_version("1.0");
            report->mutable_capabilities()->set_dictionary_version(1);
        } else if (clock_.MonoUs() - last_state_ >
                       static_cast<uint64_t>(report->max_age_ms()) * 1000U ||
                   !report->max_age_ms()) {
            report->set_validity(protocol::VALIDITY_STALE);
            for (auto& target : *report->mutable_targets())
                target.set_validity(protocol::VALIDITY_STALE);
            for (auto& cap : *report->mutable_capabilities()->mutable_targets()) {
                cap.set_available(false);
                cap.set_reason("rt_state_stale");
            }
        }
        if(boundary_latched_) {
            report->set_mode("estop");
            for(auto& cap:*report->mutable_capabilities()->mutable_targets()){cap.set_available(false);cap.set_reason("急停锁存中");}
        }
        // This is an output copy: preserve source sequence/timestamps and the
        // existing outer-age/latch precedence while expiring individual targets.
        detail::ExpirePublishedTargets(*report, clock_.MonoUs());
        report->set_uptime_s(static_cast<uint32_t>((clock_.MonoUs() - started_) / 1000000U));
        report->mutable_capabilities()->clear_cameras();
        report->mutable_capabilities()->set_max_total_video_sessions(0);
        if (last_video_ &&
            clock_.MonoUs() - last_video_ <= static_cast<uint64_t>(cfg_.status_interval_ms) * 3000U)
            for (const auto& camera : cameras_.cameras())
                *report->mutable_capabilities()->add_cameras() = camera;
        Send(Channel::Direct, message);
        Send(Channel::Relay, message);
    }
    void Tick() {
        if (!running_.load()) {
            Error error;
            acceptor_.close(error);
            auto direct = direct_;
            if (direct)
                direct->Close();
            auto cloud = cloud_;
            if (cloud)
                cloud->Close();
            io_.stop();
            return;
        }
        persistence_.Drain();
        PollIpc();
        stop_routes_.Expire(clock_.MonoUs(), [this](const auto& lost) { LostStop(lost); });
        if (clock_.MonoUs() >= next_log_sweep_) {
            next_log_sweep_ = clock_.MonoUs() + 1000000;
            if (!persistence_.Submit(256, [this]() -> PersistenceWorker::Completion {
                    if (!RotateProcessLog(cfg_.storage).ok())
                        log_healthy_ = false;
                    WriteAudit("log_retention_sweep");
                    UpdateIoHealth();
                    return {};
                }))
                poisoned_ = true;
        }
        for (auto it = waiting_.begin(); it != waiting_.end();) {
            if (clock_.MonoUs() >= it->second.deadline) {
                RejectRaw(it->second.original, it->second.channel, ErrorCode::ECommandTimeout);
                it = waiting_.erase(it);
            } else
                ++it;
        }
        if (!expiry_queued_) {
            expiry_queued_ = persistence_.Submit(256, [this]() -> PersistenceWorker::Completion {
                auto expired = processor_.ExpirePending();UpdateIoHealth();
                return [this, expired = std::move(expired)] {
                    expiry_queued_ = false;
                    for (const auto& result : expired) {
                        const auto id = result.command_result().command_id();
                        const auto found = routes_.find(id);
                        if (found == routes_.end())
                            continue;
                        if (found->second.ack_sent)
                            SendRoute(found->second, result);
                        else {
                            auto ack = NewMessage(protocol::COMMAND_ACK, clock_);
                            ack.mutable_command_ack()->set_command_id(id);
                            ack.mutable_command_ack()->set_error_code("ECOMMAND_TIMEOUT");
                            SendRoute(found->second, ack);
                        }
                        routes_.erase(found);
                    }
                };
            });
        }
        const auto now = clock_.MonoUs();
        if (direct_ && now - direct_->LastReceived() >=
                           static_cast<uint64_t>(cfg_.heartbeat_timeout_ms) * 1000U) {
            auto direct = direct_;
            direct->Close();
        }
        if (cloud_ && cloud_->Ready() &&
            now - cloud_->LastReceived() >=
                static_cast<uint64_t>(cfg_.heartbeat_timeout_ms) * 1000U) {
            auto cloud = cloud_;
            cloud->Close();
        }
        if (cloud_setup_done_ && cloud_enabled_ && !cloud_ && now >= reconnect_at_)
            StartCloud();
        if (now >= next_heartbeat_) {
            auto heartbeat = NewMessage(protocol::HEARTBEAT, clock_);
            heartbeat.mutable_heartbeat()->set_sequence(++heartbeat_sequence_);
            Send(Channel::Direct, heartbeat);
            Send(Channel::Relay, heartbeat);
            next_heartbeat_ = now + static_cast<uint64_t>(cfg_.heartbeat_interval_ms) * 1000U;
        }
        if (now >= next_status_) {
            PublishStatus();
            next_status_ = now + static_cast<uint64_t>(cfg_.status_interval_ms) * 1000U;
        }
        // Query state on startup/reconnect: PUB/SUB slow-join must not invent an empty capability
        // set.
        if (!persistence_.Failed() && state_refresh_.Due(now)) {
            ipc::Request query;
            query.set_request_id(std::string(detail::kRefreshPrefix) + NewUuidV4());
            query.set_query_state(true);
            query.set_acknowledged_safety_event_seq(safety_ack_);
            query.set_acknowledged_safety_boot_id(safety_boot_);
            if (state_refresh_.Begin(query.request_id(), now)) {
                const auto sent = ipc_.Send(query);
                if (!sent.ok()) state_refresh_.SendFailed(query.request_id(), clock_.MonoUs());
            }
        }
        // Persistence/log failure poisons ordinary admission, never the STOP listener.
        timer_.expires_after(std::chrono::milliseconds(10));
        timer_.async_wait([this](Error error) {
            if (!error)
                Tick();
        });
    }
    const DeviceConfig& cfg_;
    std::atomic<bool>& running_;
    SystemClock clock_;
    AtomicFileStore store_;
    CommandProcessor processor_;
    SafetyJournal safety_journal_;
    std::string safety_boot_;
    uint64_t safety_ack_ = 0;
    TrustedKeys stop_keys_;
    RuntimeHooks hooks_;
    asio::io_context io_;
    tcp::acceptor acceptor_;
    asio::steady_timer timer_;
    ssl::context tls_;
    middleware::IpcClient ipc_;
    detail::StateRefresh state_refresh_;
    std::shared_ptr<DirectSession> direct_;
    uint64_t direct_generation_ = 0, cloud_generation_ = 0;
    bool auth_pending_ = false;
    std::shared_ptr<CloudSession> cloud_;
    WssAddress address_;
    bool cloud_enabled_ = false, authenticated_ = false, sent_auth_ = false, cloud_setup_done_ = false;
    uint32_t backoff_ms_ = 1000, heartbeat_sequence_ = 0;
    uint64_t reconnect_at_ = 0, next_heartbeat_ = 0, next_status_ = 0,
             last_state_ = 0, last_video_ = 0;
    uint64_t started_ = 0, status_sequence_ = 0;
    std::string boot_;
    std::map<std::string, Route> routes_;
    StopCorrelations<Route> stop_routes_;
    std::map<std::string,uint64_t> observed_stop_seq_; // Only verified trusted keys; never evicted.
    protocol::StatusReport status_;
    protocol::Capabilities cameras_;
    std::map<uint64_t,WaitingAdmission> waiting_;
    uint64_t admission_token_=0,latch_seq_=0,latch_seen_mono_=0;
    std::string latch_boot_,observed_rt_boot_;
    uint64_t observed_rt_seq_=0;
    std::set<std::string> retired_rt_boots_;
    std::string authorized_clear_boot_;
    uint64_t authorized_clear_seq_ = 0, clear_stop_fence_ = 0;
    bool ready_=false,poisoned_=false,expiry_queued_=false,boundary_latched_=false;
    std::atomic<bool> io_healthy_{true};
    bool log_healthy_ = true;
    uint64_t next_log_sweep_ = 0;
    int audit_fd_ = -1;
    void* video_context_ = nullptr;
    void* video_ = nullptr;
    PersistenceWorker persistence_;
};
}  // namespace
int RunCoreWithTrustedKeys(const DeviceConfig& cfg, std::atomic<bool>& running, TrustedKeys keys, RuntimeHooks hooks) {
    try {
        Runtime runtime(cfg, running, std::move(keys),hooks);
        return runtime.Run();
    } catch (const std::exception&) {
        std::fprintf(stderr, "core 非实时运行失败；保持拒绝派发\n");
        return 1;
    }
}
int RunCore(const DeviceConfig& cfg, std::atomic<bool>& running) {
    auto trusted = LoadAuthorizedUsers(cfg.authorized_users_file);
    if (!trusted) {
        std::fprintf(stderr, "root 控制的本地授权公钥路径无效\n");
        return 2;
    }
    return RunCoreWithTrustedKeys(cfg, running, std::move(trusted.value()));
}
}  // namespace km3::core
