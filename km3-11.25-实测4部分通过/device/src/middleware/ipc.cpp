#include "km3/middleware/ipc.hpp"
#include <cerrno>
#include <stdexcept>
#include <sys/stat.h>
#include <thread>
#include <unistd.h>
#include <zmq.h>

namespace km3::middleware {
namespace {
constexpr std::size_t kMaxWireBytes = 1024 * 1024;
struct Sockets {
    void* context = nullptr;
    void* command = nullptr;
    void* state = nullptr;
    std::thread::id owner = std::this_thread::get_id();
    bool IsOwner() const noexcept { return owner == std::this_thread::get_id(); }
    ~Sockets() {
        if (command)
            zmq_close(command);
        if (state)
            zmq_close(state);
        if (context)
            zmq_ctx_term(context);
    }
    void Open(const std::string& a, const std::string& b, bool server, int high_water) {
        if (high_water < 1 || high_water > 65536)
            throw std::invalid_argument("invalid IPC high water");
        if (!IsPrivateIpcEndpoint(a) || !IsPrivateIpcEndpoint(b) || a == b)
            throw std::invalid_argument("private absolute ipc endpoints required");
        context = zmq_ctx_new();
        if (!context)
            throw std::runtime_error("zmq context");
        command = zmq_socket(context, server ? ZMQ_ROUTER : ZMQ_DEALER);
        state = zmq_socket(context, server ? ZMQ_PUB : ZMQ_SUB);
        if (!command || !state)
            throw std::runtime_error("zmq socket");
        const int zero = 0;
        const std::int64_t max_bytes = static_cast<std::int64_t>(kMaxWireBytes);
        for (void* socket : {command, state}) {
            zmq_setsockopt(socket, ZMQ_LINGER, &zero, sizeof(zero));
            zmq_setsockopt(socket, ZMQ_SNDHWM, &high_water, sizeof(high_water));
            zmq_setsockopt(socket, ZMQ_RCVHWM, &high_water, sizeof(high_water));
            zmq_setsockopt(socket, ZMQ_MAXMSGSIZE, &max_bytes, sizeof(max_bytes));
        }
        if (server) {
            const int mandatory = 1;
            zmq_setsockopt(command, ZMQ_ROUTER_MANDATORY, &mandatory, sizeof(mandatory));
            const uid_t uid = ::geteuid();
            if (zmq_setsockopt(command, ZMQ_IPC_FILTER_UID, &uid, sizeof(uid)) != 0)
                throw std::runtime_error("zmq uid filter");
            if (zmq_bind(command, a.c_str()) || zmq_bind(state, b.c_str()))
                throw std::runtime_error("zmq private endpoint bind");
            if (::chmod(a.substr(6).c_str(), 0600) || ::chmod(b.substr(6).c_str(), 0600))
                throw std::runtime_error("zmq private endpoint permissions");
        } else {
            zmq_setsockopt(state, ZMQ_SUBSCRIBE, "", 0);
            if (zmq_connect(command, a.c_str()) || zmq_connect(state, b.c_str()))
                throw std::runtime_error("zmq private endpoint connect");
        }
    }
};
bool Ready(void* socket, int timeout_ms) {
    zmq_pollitem_t item{socket, 0, ZMQ_POLLIN, 0};
    return zmq_poll(&item, 1, timeout_ms < 0 ? 0 : timeout_ms) > 0 && (item.revents & ZMQ_POLLIN);
}
bool ReceiveFrame(void* socket, std::string& out, bool& more) {
    zmq_msg_t message;
    zmq_msg_init(&message);
    const int n = zmq_msg_recv(&message, socket, ZMQ_DONTWAIT);
    if (n < 0) {
        zmq_msg_close(&message);
        return false;
    }
    more = zmq_msg_more(&message) != 0;
    if (static_cast<std::size_t>(n) > kMaxWireBytes) {
        zmq_msg_close(&message);
        return false;
    }
    out.assign(static_cast<const char*>(zmq_msg_data(&message)), static_cast<std::size_t>(n));
    zmq_msg_close(&message);
    return true;
}
Status SendFrame(void* socket, const std::string& bytes, int flags = 0) {
    if (bytes.size() > kMaxWireBytes)
        return Status(ErrorCode::EInvalidRequest);
    if (zmq_send(socket, bytes.data(), bytes.size(), flags | ZMQ_DONTWAIT) >= 0)
        return Status::Ok();
    return Status(errno == EAGAIN ? ErrorCode::EDeviceBusy : ErrorCode::EDeviceOffline);
}
}  // namespace
bool IsPrivateIpcEndpoint(const std::string& endpoint) noexcept {
    return endpoint.rfind("ipc:///", 0) == 0 && endpoint.size() > 7 &&
           endpoint.find("..") == std::string::npos && endpoint.find('\0') == std::string::npos;
}
struct IpcClient::Impl : Sockets {};
struct RtIpcServer::Impl : Sockets {};
IpcClient::IpcClient(const std::string& a, const std::string& b, int high_water)
    : impl_(std::make_unique<Impl>()) {
    impl_->Open(a, b, false, high_water);
}
IpcClient::~IpcClient() = default;
Status IpcClient::Send(const ipc::Request& request) {
    if (!impl_->IsOwner())
        return Status(ErrorCode::EPermission);
    return SendFrame(impl_->command, request.SerializeAsString());
}
bool IpcClient::Poll(ipc::Reply& reply, int timeout) {
    if (!impl_->IsOwner() || !Ready(impl_->command, timeout))
        return false;
    std::string bytes;
    bool more = false;
    return ReceiveFrame(impl_->command, bytes, more) && !more && reply.ParseFromString(bytes);
}
bool IpcClient::PollState(ipc::State& state, int timeout) {
    if (!impl_->IsOwner() || !Ready(impl_->state, timeout))
        return false;
    std::string bytes;
    bool more = false;
    return ReceiveFrame(impl_->state, bytes, more) && !more && state.ParseFromString(bytes);
}
RtIpcServer::RtIpcServer(const std::string& a, const std::string& b, int high_water)
    : impl_(std::make_unique<Impl>()) {
    impl_->Open(a, b, true, high_water);
}
RtIpcServer::~RtIpcServer() = default;
bool RtIpcServer::Receive(ipc::Request& request, std::string& routing, int timeout) {
    if (!impl_->IsOwner() || !Ready(impl_->command, timeout))
        return false;
    bool more = false;
    std::string bytes;
    if (!ReceiveFrame(impl_->command, routing, more) || !more)
        return false;
    if (!ReceiveFrame(impl_->command, bytes, more))
        return false;
    if (more) {
        while (more) {
            std::string discarded;
            if (!ReceiveFrame(impl_->command, discarded, more))
                break;
        }
        return false;
    }
    return request.ParseFromString(bytes);
}
Status RtIpcServer::SendReply(const std::string& routing, const ipc::Reply& reply) {
    if (!impl_->IsOwner())
        return Status(ErrorCode::EPermission);
    // ROUTER commits a multipart atomically once its routing frame is accepted.
    const auto bytes = reply.SerializeAsString();
    if (bytes.size() > kMaxWireBytes)
        return Status(ErrorCode::EInvalidRequest);
    auto first = SendFrame(impl_->command, routing, ZMQ_SNDMORE);
    if (!first.ok())
        return first;
    return SendFrame(impl_->command, bytes);
}
Status RtIpcServer::Publish(const ipc::State& state) {
    if (!impl_->IsOwner())
        return Status(ErrorCode::EPermission);
    return SendFrame(impl_->state, state.SerializeAsString());
}
}  // namespace km3::middleware
