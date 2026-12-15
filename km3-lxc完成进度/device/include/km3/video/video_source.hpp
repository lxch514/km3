#pragma once
/**
 * @file video_source.hpp
 * @brief 单路摄像头采集 + 硬件 H.264 编码管线。
 * @hardware UVC 摄像头（MJPG 输出）+ TL3588 VPU（mppjpegdec / mpph264enc）
 * @note 每个机位独占采集线程和编码管线。
 */
#include <atomic>
#include <cstdint>
#include <memory>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "km3/video/video_hub.hpp"
#include "km3/video/video_types.hpp"

struct _GstElement;
struct _GstAppSink;

namespace km3::video {

// UVC 直读侧的上下文，定义在 .cpp，头文件不引 libuvc。
struct UvcState;

// 单路管线的生命周期阶段。停在哪个阶段，就说明这一路卡在哪一层。
enum class SourceStage : std::uint8_t {
    Idle,              // 还没开始
    PipelineCreated,   // 管线对象已建出来
    Playing,           // 管线进入 PLAYING
    UvcOpened,         // UVC 设备已打开
    Streaming,         // UVC 采集已启动
    FirstJpeg,         // 收到第一张完整 JPEG
    FirstEncoded,      // 输出第一个编码访问单元
    CaptureStopped,    // 停止采集
    PipelineReleased,  // 释放管线
};

class CameraSource {
public:
    CameraSource(std::uint32_t index, CameraSpec spec, StreamHub& hub);
    ~CameraSource();

    CameraSource(const CameraSource&) = delete;
    CameraSource& operator=(const CameraSource&) = delete;

    // 解析设备节点并启动管线。失败只写状态与日志，不抛异常、不退出进程。
    bool Start();
    // 停采集并释放管线。返回 false 表示采集线程卡在驱动调用里没退出（已放弃等待）。
    bool Stop();

    // 当前是否还停在首帧之前的某个阶段，供上层点名"卡住的那一路"。
    bool StartupStalled(std::uint64_t now_us, std::uint64_t limit_us) const;
    SourceStage stage() const {
        return static_cast<SourceStage>(stage_pub_.load(std::memory_order_relaxed));
    }
    static const char* StageName(SourceStage stage);

    const std::string& node() const { return node_; }
    bool test_pattern() const { return spec_.source == SourceKind::TestPattern; }

private:
    void Run();
    bool BuildPipeline(std::string& error);
    // 生命周期打点：记录阶段、进入时刻与相对上一阶段的耗时。
    void MarkStage(SourceStage stage);
    // 当前阶段上的一次失败，只打一行，不改阶段。
    void MarkStageFailure(const char* reason);
    // 把 UVC 侧计数器同步到本路快照，日志与状态用同一份数字。
    void RefreshCounters();
    void AppendBusReason(std::string& error);
    void TeardownPipeline();
    bool HandleSample(std::string& error);
    bool CheckBus(std::string& error);
    void RefreshStatus(std::uint64_t now_ms, bool online, const std::string& error);
    void UpdateStatus(bool online, const std::string& error);

    // UVC 直读：自己开设备、自己喂 appsrc，管线里不出现 v4l2src。
    bool OpenUvc(std::string& error);
    void CloseUvc();
    bool PushUvcFrame(std::string& error);

    std::uint32_t index_;
    CameraSpec spec_;
    StreamHub& hub_;
    std::string node_;
    std::thread worker_;
    std::atomic<bool> running_{false};
    /** 采集线程已经退出循环：Stop() 靠它做有界等待，不去无限 join */
    std::atomic<bool> worker_done_{false};

    _GstElement* pipeline_ = nullptr;
    _GstElement* sink_ = nullptr;
    _GstElement* appsrc_ = nullptr;
    std::unique_ptr<UvcState> uvc_;
    std::uint64_t uvc_seq_ = 0;
    std::uint64_t last_capture_us_ = 0;
    bool capture_timing_logged_ = false;
    /** 起始相位错开：本路还要丢掉多少张采集帧才送管线（六路不同时涌 IDR） */
    std::uint32_t stagger_skip_frames_ = 0;
    std::uint32_t stagger_remaining_ = 0;
    /** 坏帧统计的打印限频（10 秒一次，只在真的出现过才打） */
    std::uint64_t next_jpeg_stat_ms_ = 0;
    /** 关键帧观测：张数、大小、间隔与时刻，用来判断六路是否同时出峰值 */
    std::uint64_t next_idr_stat_ms_ = 0;
    std::uint64_t idr_count_ = 0;
    std::uint64_t last_idr_size_ = 0;
    std::uint64_t last_idr_ms_ = 0;
    std::int64_t idr_interval_ms_ = 0;

    std::uint64_t frames_ = 0;
    std::uint64_t bytes_ = 0;
    std::uint64_t restarts_ = 0;
    std::uint32_t build_failures_ = 0;
    std::uint64_t last_output_ms_ = 0;
    std::uint64_t last_status_ms_ = 0;
    std::string last_logged_error_;   // 同一条错误只打一次，避免重建循环刷屏
    std::vector<std::pair<std::uint64_t, std::uint64_t>> window_;   // (毫秒, 累计字节)

    /** 生命周期诊断：当前阶段、本阶段起始时刻与连续首帧未出的次数 */
    SourceStage stage_ = SourceStage::Idle;
    std::uint64_t stage_started_us_ = 0;
    /** 阶段快照：采集线程写、主线程读，只用于点名"卡在哪一层" */
    std::atomic<std::uint8_t> stage_pub_{0};
    std::atomic<std::uint64_t> stage_started_pub_us_{0};
    std::uint32_t first_frame_fails_ = 0;
    /** 计数：送入编码的帧、已上报的完整 JPEG、坏帧快照，与编码输出（frames_）对齐看停在哪一层 */
    std::uint64_t submitted_ = 0;
    std::uint64_t jpeg_ok_ = 0;
    std::uint64_t jpeg_bad_ = 0;
    std::uint64_t next_counters_ms_ = 0;
};

}  // namespace km3::video
