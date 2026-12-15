#pragma once
/**
 * @file video_server.hpp
 * @brief T03 视频会话端点：相机目录与会话申请/释放；媒体由 RTSP 推流端提供。
 * @note 路径与字段按 上位机与视频接口规范.md §6.1/§6.2 的候选契约实现，
 *       目录字段与 km3.proto 的 CameraCapability/CameraProfile 一一对应。
 *       媒体协议是框架约定的 RTSP，stream_uri 指向 RTSP 推流端，不在这里出字节流。
 */
#include <atomic>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "km3/video/video_hub.hpp"
#include "km3/video/video_plan.hpp"
#include "km3/video/video_session.hpp"

namespace km3::video {

class VideoServer {
public:
    VideoServer(const VideoPlan& plan, StreamHub& hub, SessionRegistry& sessions,
                std::string device_id, std::string boot_id);
    ~VideoServer();

    VideoServer(const VideoServer&) = delete;
    VideoServer& operator=(const VideoServer&) = delete;

    bool Start(std::string& error);
    void Stop();
    std::uint16_t port() const { return port_; }

private:
    struct Request {
        std::string method;
        std::string path;
        std::string host;      // 用于拼 stream_uri，设备不知道自己对外地址
        std::string body;
    };

    struct Connection {
        std::thread worker;
        std::atomic<bool> done{false};
    };

    void AcceptLoop();
    void ReapFinished();
    void Serve(int fd);
    bool ReadRequest(int fd, Request& request);
    void StopAllConnections();

    void SendCatalog(int fd, const Request& request);
    void OpenSession(int fd, const Request& request);
    void ReleaseSession(int fd, const std::string& session_id);

    std::string StreamUri(const Request& request, const std::string& session_id) const;
    bool SendText(int fd, int status, const char* reason, const char* content_type,
                  const std::string& body);
    void SendError(int fd, int status, const std::string& error_code, bool retryable,
                   const std::string& message);

    const VideoPlan& plan_;
    StreamHub& hub_;
    SessionRegistry& sessions_;
    std::string device_id_;
    std::string boot_id_;

    int listen_fd_ = -1;
    std::uint16_t port_ = 0;
    std::atomic<bool> running_{false};
    std::thread accept_thread_;

    std::mutex connections_mutex_;
    std::vector<std::unique_ptr<Connection>> connections_;
    std::vector<int> active_fds_;
};

}  // namespace km3::video
