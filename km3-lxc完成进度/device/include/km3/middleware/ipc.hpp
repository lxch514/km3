#pragma once
// Non-RT, thread-affine IPC. Construct/use/destroy each object on one owner
// thread. No socket or protobuf object may enter the RT bridge.
#include "km3/result.hpp"
#include "km3_ipc.pb.h"
#include <memory>
#include <string>

namespace km3::middleware {
class IpcClient {
public:
    IpcClient(const std::string& command_endpoint, const std::string& state_endpoint,
              int high_water = 1024);
    ~IpcClient();
    IpcClient(const IpcClient&) = delete;
    IpcClient& operator=(const IpcClient&) = delete;
    Status Send(const ipc::Request& request);
    bool Poll(ipc::Reply& reply, int timeout_ms = 0);
    bool PollState(ipc::State& state, int timeout_ms = 0);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
class RtIpcServer {
public:
    RtIpcServer(const std::string& command_endpoint, const std::string& state_endpoint,
                int high_water = 1024);
    ~RtIpcServer();
    RtIpcServer(const RtIpcServer&) = delete;
    RtIpcServer& operator=(const RtIpcServer&) = delete;
    bool Receive(ipc::Request& request, std::string& routing_id, int timeout_ms = 0);
    Status SendReply(const std::string& routing_id, const ipc::Reply& reply);
    Status Publish(const ipc::State& state);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
bool IsPrivateIpcEndpoint(const std::string& endpoint) noexcept;
}  // namespace km3::middleware
