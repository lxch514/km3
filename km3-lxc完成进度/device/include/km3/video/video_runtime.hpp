#pragma once
/**
 * @file video_runtime.hpp
 * @brief km3-video 的运行装配：采集管线、会话准入、RTSP 推流、目录上报。
 * @hardware UVC 摄像头（MJPG）+ TL3588 VPU
 * @note 入口 main.cpp 只做三件事：解析参数、通过配置门槛、装配/等待本类。
 *       这样视频的具体实现全部落在这里，进程入口保持与框架原样一致。
 */
#include <atomic>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "km3/config.hpp"
#include "km3/video/rtsp_server.hpp"
#include "km3/video/video_hub.hpp"
#include "km3/video/video_plan.hpp"
#include "km3/video/video_server.hpp"
#include "km3/video/video_session.hpp"
#include "km3/video/video_source.hpp"

namespace km3::video {

class VideoRuntime {
public:
    VideoRuntime(const DeviceConfig& config, std::string config_path);
    ~VideoRuntime();

    VideoRuntime(const VideoRuntime&) = delete;
    VideoRuntime& operator=(const VideoRuntime&) = delete;

    // 装配并启动；配置非法返回 false（此时不会有线程遗留）。
    bool Start();
    // 阻塞到 running 变为 false，再回收全部资源。
    void Wait(const std::atomic<bool>& running);
    void Stop();

private:
    bool StartSources();

    const DeviceConfig& config_;
    std::string config_path_;
    std::string boot_id_;   // 本次进程启动代次，目录与会话响应共用同一个值
    VideoPlan plan_;
    StreamHub hub_;
    std::unique_ptr<SessionRegistry> sessions_;
    std::unique_ptr<RtspServer> rtsp_;
    std::unique_ptr<VideoServer> server_;
    std::vector<std::unique_ptr<CameraSource>> sources_;
    std::thread publisher_;
    std::atomic<bool> publisher_running_{true};
    bool started_ = false;
};

}  // namespace km3::video
