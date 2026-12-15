#pragma once
/**
 * @file video_hub.hpp
 * @brief 编码帧的分发中心：每路采集线程只推一次，由各观看端各自的队列消费。
 * @note 慢观看端不许反压采集线程。队列满时**整队清空并重新等关键帧**，绝不跨越参考链继续发 P 帧——那会让画面花屏而且看不出原因。
 */
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <vector>

#include "km3/video/video_types.hpp"

namespace km3::video {

// 一个已编码访问单元（Annex-B，含 SPS/PPS 的 IDR 帧 key=true）。
struct EncodedFrame {
    std::uint32_t camera = 0;
    bool key = false;
    std::uint64_t capture_us = 0;
    std::vector<std::uint8_t> data;
};

// 单个观看端的有界帧队列。
class FrameQueue {
public:
    FrameQueue(std::uint32_t camera, std::size_t capacity, std::size_t max_bytes,
               std::uint64_t max_age_us);
    std::uint32_t camera() const { return camera_; }

    
    // 返回 false 表示本帧被丢弃；调用方据此统计，不重试。
    bool Push(const EncodedFrame& frame, std::uint64_t now_us);
    bool Pop(EncodedFrame& out, std::chrono::milliseconds timeout);
    void Reset();   // 断流/积压/格式变化后重新等关键帧
    void Close();

    std::uint64_t resyncs() const;
    std::size_t size() const;

private:
    mutable std::mutex mutex_;
    std::condition_variable ready_;
    std::deque<EncodedFrame> queue_;
    void ResetLocked();
    const std::uint32_t camera_;
    const std::size_t capacity_;
    const std::size_t max_bytes_;
    const std::uint64_t max_age_us_;
    std::size_t bytes_ = 0;
    bool wait_key_ = true;
    bool closed_ = false;
    std::uint64_t resyncs_ = 0;
};

// 采集线程与观看端之间的唯一交点。状态写入与读取都走这里。
class StreamHub {
public:
    void Configure(std::size_t cameras, std::size_t queue_capacity, std::size_t queue_max_bytes,
                   std::uint64_t frame_max_age_us);
    std::size_t cameras() const;

    std::shared_ptr<FrameQueue> Subscribe(std::uint32_t camera);
    void ResetCamera(std::uint32_t camera);
    void Unsubscribe(const std::shared_ptr<FrameQueue>& queue);

    void Publish(std::uint32_t camera, bool key, std::uint64_t capture_us,
                 const std::uint8_t* data, std::size_t size);

    void SetStatus(std::uint32_t camera, const CameraStatus& status);
    CameraStatus Status(std::uint32_t camera) const;

    // 关键帧里携带的 SPS/PPS，供 RTSP 的 SDP 使用；还没出关键帧时返回 false。
    bool ParameterSets(std::uint32_t camera, std::vector<std::uint8_t>& sps,
                       std::vector<std::uint8_t>& pps) const;

    std::uint64_t ResyncTotal() const;

private:
    mutable std::mutex mutex_;
    std::vector<CameraStatus> status_;
    std::vector<std::vector<std::uint8_t>> sps_;
    std::vector<std::vector<std::uint8_t>> pps_;
    std::vector<std::shared_ptr<FrameQueue>> subscribers_;
    std::size_t queue_capacity_ = 8;
    std::size_t queue_max_bytes_ = 524288;
    std::uint64_t frame_max_age_us_ = 250000;
    std::uint64_t closed_resyncs_ = 0;
};

}  // namespace km3::video
