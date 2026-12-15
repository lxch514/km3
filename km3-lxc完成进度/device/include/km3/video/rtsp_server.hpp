#pragma once
/**
 * @file rtsp_server.hpp
 * @brief RTSP 推流端：把每路已编码的 H.264 按会话分发出去，媒体走 TCP 交织通道。
 * @hardware TL3588 + 板端网口/无线链路
 * @note 按 系统总体架构.md §6.3「推流（RTSP）→ 上位机」与 设备端程序架构.md §2.3.2
 *       StreamPublisher 的职责实现。一路会话一条 RTSP 连接，只提供 RTP/AVP/TCP，
 *       不提供 UDP、组播与录像；URL 形如 rtsp://<host>:<port>/live/<session_id>。
 */
#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "km3/video/video_hub.hpp"
#include "km3/video/video_plan.hpp"
#include "km3/video/video_session.hpp"

namespace km3::video {

class RtspServer {
public:
    RtspServer(const VideoPlan& plan, StreamHub& hub, SessionRegistry& sessions);
    ~RtspServer();

    RtspServer(const RtspServer&) = delete;
    RtspServer& operator=(const RtspServer&) = delete;

    bool Start(std::string& error);
    void Stop();
    std::uint16_t port() const { return port_; }

private:
    struct Connection;

    struct Request {
        std::string method;
        std::string uri;
        std::string cseq;
        std::vector<std::pair<std::string, std::string>> headers;   // 键已转小写
    };

    void AcceptLoop();
    void ReapFinished();
    void StopAllConnections();
    void RunConnection(Connection& connection);

    // 非阻塞读：0 表示没等到数据，>0 有数据，<0 连接已断。
    int FillSocket(Connection& connection, int timeout_ms);
    bool TakeRequest(Connection& connection, Request& request);
    void HandleRequest(Connection& connection, const Request& request, bool& keep_alive);
    bool PumpFrames(Connection& connection);

    bool HandleDescribe(Connection& connection, const Request& request);
    bool HandleSetup(Connection& connection, const Request& request);
    bool HandlePlay(Connection& connection, const Request& request);
    void HandleTeardown(Connection& connection, const Request& request);

    bool BuildSdp(std::uint32_t camera_index, const std::string& session_id,
                  std::string& sdp) const;
    std::string HeaderOf(const Request& request, const std::string& name) const;
    std::string SessionIdOfUri(const std::string& uri) const;
    bool SendResponse(Connection& connection, const std::string& cseq, int status,
                      const std::string& reason,
                      const std::vector<std::pair<std::string, std::string>>& headers,
                      const std::string& body);
    enum class PacketSend { Sent, DropFrame, Close };
    PacketSend SendInterleaved(Connection& connection, int channel, const std::uint8_t* data,
                               std::size_t size, std::uint64_t deadline_us);

    const VideoPlan& plan_;
    StreamHub& hub_;
    SessionRegistry& sessions_;

    int listen_fd_ = -1;
    std::uint16_t port_ = 0;
    std::atomic<bool> running_{false};
    std::thread accept_thread_;

    std::mutex connections_mutex_;
    std::vector<std::unique_ptr<Connection>> connections_;
    std::vector<int> active_fds_;
};

}  // namespace km3::video
