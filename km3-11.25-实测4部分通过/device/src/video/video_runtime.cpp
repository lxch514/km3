/**
 * @file video_runtime.cpp
 * @brief 视频运行装配：解析节点、起多路管线、起 RTSP 推流、起会话端点与目录上报。
 * @hardware UVC 摄像头（MJPG）+ TL3588 VPU
 * @note 任何一路失败都只影响这一路：进程继续，状态里报 fault，其余路照常出图。
 */
#include "km3/video/video_runtime.hpp"

#include <chrono>
#include <cstdio>
#include <utility>

#include "km3/clock.hpp"
#include "km3/core/command_processor.hpp"
#include "km3/video/camera_nodes.hpp"
#include "km3/video/catalog.hpp"

namespace km3::video {

namespace {

/** 启动阶段停在这里超过这么久，就认定这一路卡在驱动调用里 */
constexpr std::uint64_t kStuckStageUs = 10ULL * 1000ULL * 1000ULL;

// 卡在 libuvc 里的采集对象：线程还在用它的成员，不能析构。
// 故意不释放（进程退出时一起消失），换进程能正常退出、不落成 SIGKILL。
std::vector<std::unique_ptr<CameraSource>>& StuckSources() {
    static auto* stuck = new std::vector<std::unique_ptr<CameraSource>>();
    return *stuck;
}

}  // namespace

VideoRuntime::VideoRuntime(const DeviceConfig& config, std::string config_path)
    : config_(config), config_path_(std::move(config_path)) {}

VideoRuntime::~VideoRuntime() {
    Stop();
}

bool VideoRuntime::Start() {
    if (started_) {
        return true;
    }
    auto planned = LoadVideoPlanFile(config_path_);
    if (!planned) {
        std::fprintf(stderr, "km3-video: video 段非法或缺少必填项（见 video 配置说明）\n");
        return false;
    }
    plan_ = planned.value();
    boot_id_ = core::NewUuidV4();
    hub_.Configure(plan_.cameras.size(), plan_.queue_capacity, plan_.queue_max_bytes,
                   static_cast<std::uint64_t>(plan_.frame_max_age_ms) * 1000U);
    sessions_ = std::make_unique<SessionRegistry>(plan_.max_total_sessions,
                                                  plan_.max_sessions_per_camera,
                                                  plan_.session_ttl_ms);

    std::printf("km3-video: 录像关闭；%zu 路相机；boot_id=%s\n", plan_.cameras.size(),
                boot_id_.c_str());
    for (std::size_t i = 0; i < plan_.cameras.size(); ++i) {
        const auto& spec = plan_.cameras[i];
        std::printf("  [%zu] %-12s %-8s %ux%u@%u %u kbps %s -> %s\n", i, spec.id.c_str(),
                    spec.label.c_str(), spec.width, spec.height, spec.fps, spec.bitrate_kbps,
                    spec.source == SourceKind::TestPattern
                        ? "测试图"
                        : (spec.source == SourceKind::Uvc ? "UVC直读" : "V4L2"),
                    !spec.usb_port_path.empty() ? "（按物理端口绑定）"
                    : (spec.device.empty() ? "（按序号解析）" : spec.device.c_str()));
    }

    started_ = true;

    // 媒体走 RTSP（框架约定的推流方式），会话端点只发目录与会话。
    rtsp_ = std::make_unique<RtspServer>(plan_, hub_, *sessions_);
    if (plan_.rtsp_port != 0) {
        std::string error;
        if (!rtsp_->Start(error)) {
            std::fprintf(stderr, "km3-video: RTSP 推流未启动: %s\n", error.c_str());
            Stop();
            return false;
        }
    } else {
        std::fprintf(stderr, "km3-video: 未配置 video.stream.rtsp_port，不出流\n");
    }

    server_ = std::make_unique<VideoServer>(plan_, hub_, *sessions_, config_.device_id, boot_id_);
    if (plan_.stream_port != 0) {
        std::string error;
        if (!server_->Start(error)) {
            std::fprintf(stderr, "km3-video: 会话端点未启动: %s\n", error.c_str());
            Stop();
            return false;
        }
    }

    StartSources();
    if (config_.ipc.video_endpoint.empty()) {
        std::fprintf(stderr, "km3-video: 未配置 ipc.video_endpoint，单模块模式不上报目录\n");
    } else {
        publisher_running_.store(true);
        publisher_ = std::thread([this] {
            if (RunCatalogPublisher(config_, plan_, hub_, *sessions_, boot_id_,
                                    publisher_running_) != 0) {
                std::fprintf(stderr, "km3-video: 目录上报退出（IPC 不可达），视频继续运行\n");
            }
        });
    }
    return true;
}

bool VideoRuntime::StartSources() {
#if defined(KM3_VIDEO_NO_GST)
    std::fprintf(stderr, "km3-video: 本次构建未链接 GStreamer，仅发布目录，不采集不编码\n");
    return false;
#else
    // 没写 device 的相机按 USB 拓扑顺序解析，不依赖随时会变的 /dev/videoN。
    const auto nodes = EnumerateMjpegCameras();
    std::size_t started = 0;
    std::size_t failed = 0;
    for (std::size_t i = 0; i < plan_.cameras.size(); ++i) {
        auto& spec = plan_.cameras[i];
        // 直读由 libuvc 自己按 USB 拓扑枚举，不需要 /dev/videoN 节点：
        // 走下面那条解析就会被误判成"没找到摄像头"。
        if (spec.source != SourceKind::TestPattern && spec.source != SourceKind::Uvc &&
            spec.device.empty() && spec.usb_port_path.empty()) {
            if (spec.index >= nodes.size()) {
                std::fprintf(stderr,
                             "km3-video: %s 需要第 %u 路 UVC 节点，当前只枚举到 %zu 路（本路不启动，"
                             "其余路照常）\n",
                             spec.id.c_str(), spec.index, nodes.size());
                ++failed;
                continue;
            }
            spec.device = nodes[spec.index].node;
        }
        sources_.push_back(std::make_unique<CameraSource>(static_cast<std::uint32_t>(i), spec, hub_));
        if (sources_.back()->Start()) {
            ++started;
        } else {
            // 线程都没起来：这一路标记为故障，但保留在列表里，状态与目录照样能查到它。
            ++failed;
            std::fprintf(stderr, "km3-video: %s 采集线程未能启动，本路标记为故障，其余路继续\n",
                         spec.id.c_str());
        }
    }
    // 一行汇总：六路里谁没起来，开机日志里直接看得见。
    std::fprintf(stderr, "km3-video: 采集启动 %zu 路，未能启动 %zu 路（每路独立，互不影响）\n",
                 started, failed);
    return true;
#endif
}

void VideoRuntime::Wait(const std::atomic<bool>& running) {
    // 采集线程一旦卡在驱动调用里，它自己没机会报错，只能由这里点名。
    std::vector<bool> reported(sources_.size(), false);
    while (running.load()) {
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
        const std::uint64_t now_us = MonotonicUs();
        for (std::size_t i = 0; i < sources_.size() && i < reported.size(); ++i) {
            if (reported[i] || !sources_[i]->StartupStalled(now_us, kStuckStageUs)) {
                continue;
            }
            reported[i] = true;
            std::fprintf(stderr,
                         "km3-video: 第 %zu 路停在「%s」超过 10 秒未推进（其余路照常出图）；"
                         "该路需重启进程才能恢复\n",
                         i, CameraSource::StageName(sources_[i]->stage()));
        }
    }
    Stop();
}

void VideoRuntime::Stop() {
    if (!started_) {
        return;
    }
    started_ = false;
    std::printf("km3-video: 回收资源\n");
    if (rtsp_) {
        rtsp_->Stop();
    }
    if (server_) {
        server_->Stop();
    }
    for (std::size_t i = 0; i < sources_.size(); ++i) {
        const std::uint64_t stop_us = MonotonicUs();
        const bool stopped = sources_[i]->Stop();
        const std::uint64_t elapsed_ms = (MonotonicUs() - stop_us) / 1000ULL;
        // 停采集+释放管线慢的这一路单独打一行：回收阶段的阻塞点只能靠这个时间看出来。
        if (elapsed_ms >= 300) {
            std::fprintf(stderr, "km3-video: 第 %zu 路回收耗时 %llu ms\n", i,
                         static_cast<unsigned long long>(elapsed_ms));
        }
        if (!stopped) {
            // 线程卡在驱动调用里不出来：宁可留着不发，也不能在它还在用时析构。
            std::fprintf(stderr,
                         "km3-video: 第 %zu 路采集线程未退出（停在「%s」），放弃等待并保留该对象；"
                         "其余路正常回收\n",
                         i, CameraSource::StageName(sources_[i]->stage()));
            StuckSources().push_back(std::move(sources_[i]));
        }
    }
    sources_.clear();
    publisher_running_.store(false);
    if (publisher_.joinable()) {
        publisher_.join();
    }
}

}  // namespace km3::video
