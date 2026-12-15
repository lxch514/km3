/**
 * @file video_hub.cpp
 * @brief 编码帧分发与各观看端的有界队列。
 * @hardware 无
 * @note 单路队列按帧数、字节数和采集帧龄限流。
 */
#include "km3/video/video_hub.hpp"

#include <algorithm>
#include "km3/clock.hpp"

namespace km3::video {

namespace {

// 从 Annex-B 码流里取出 SPS(7) 与 PPS(8)，输出不含起始码。
void ScanParameterSets(const std::uint8_t* data, std::size_t size,
                       std::vector<std::uint8_t>& sps, std::vector<std::uint8_t>& pps) {
    std::size_t index = 0;
    std::size_t start = 0;
    bool inside = false;
    while (index + 3 <= size) {
        const bool three = data[index] == 0 && data[index + 1] == 0 && data[index + 2] == 1;
        const bool four = index + 4 <= size && data[index] == 0 && data[index + 1] == 0 &&
                          data[index + 2] == 0 && data[index + 3] == 1;
        if (!three && !four) {
            ++index;
            continue;
        }
        if (inside && index > start) {
            const std::uint8_t type = static_cast<std::uint8_t>(data[start] & 0x1F);
            if (type == 7 && sps.empty()) {
                sps.assign(data + start, data + index);
            } else if (type == 8 && pps.empty()) {
                pps.assign(data + start, data + index);
            }
            if (!sps.empty() && !pps.empty()) {
                return;
            }
        }
        index += four ? 4 : 3;
        start = index;
        inside = true;
    }
    if (inside && start < size) {
        const std::uint8_t type = static_cast<std::uint8_t>(data[start] & 0x1F);
        if (type == 7 && sps.empty()) {
            sps.assign(data + start, data + size);
        } else if (type == 8 && pps.empty()) {
            pps.assign(data + start, data + size);
        }
    }
}

}  // namespace

FrameQueue::FrameQueue(std::uint32_t camera, std::size_t capacity, std::size_t max_bytes,
                       std::uint64_t max_age_us)
    : camera_(camera), capacity_(capacity), max_bytes_(max_bytes), max_age_us_(max_age_us) {}

bool FrameQueue::Push(const EncodedFrame& frame, std::uint64_t now_us) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (closed_ || frame.camera != camera_) {
        return false;
    }
    const auto expired = [now_us, this](const EncodedFrame& sample) {
        return sample.capture_us == 0 || sample.capture_us > now_us ||
               now_us - sample.capture_us >= max_age_us_;
    };
    if (!queue_.empty() && expired(queue_.front())) {
        ResetLocked();
    }
    if (frame.data.size() > max_bytes_ || expired(frame)) {
        if (!wait_key_) {
            ResetLocked();
        }
        return false;
    }
    if (queue_.size() >= capacity_ || frame.data.size() > max_bytes_ - bytes_) {
        ResetLocked();
    }
    if (wait_key_ && !frame.key) {
        return false;
    }
    wait_key_ = false;
    queue_.push_back(frame);
    bytes_ += frame.data.size();
    ready_.notify_one();
    return true;
}

bool FrameQueue::Pop(EncodedFrame& out, std::chrono::milliseconds timeout) {
    std::unique_lock<std::mutex> lock(mutex_);
    if (!ready_.wait_for(lock, timeout, [this] { return closed_ || !queue_.empty(); })) {
        return false;
    }
    if (queue_.empty()) {
        return false;
    }
    bytes_ -= queue_.front().data.size();
    out = std::move(queue_.front());
    queue_.pop_front();
    return true;
}

void FrameQueue::Reset() {
    std::lock_guard<std::mutex> lock(mutex_);
    ResetLocked();
}

void FrameQueue::ResetLocked() {
    queue_.clear();
    bytes_ = 0;
    wait_key_ = true;
    ++resyncs_;
}

void FrameQueue::Close() {
    std::lock_guard<std::mutex> lock(mutex_);
    closed_ = true;
    queue_.clear();
    bytes_ = 0;
    ready_.notify_all();
}

std::uint64_t FrameQueue::resyncs() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return resyncs_;
}

std::size_t FrameQueue::size() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return queue_.size();
}

void StreamHub::Configure(std::size_t cameras, std::size_t queue_capacity,
                          std::size_t queue_max_bytes, std::uint64_t frame_max_age_us) {
    std::lock_guard<std::mutex> lock(mutex_);
    status_.assign(cameras, CameraStatus{});
    sps_.assign(cameras, std::vector<std::uint8_t>());
    pps_.assign(cameras, std::vector<std::uint8_t>());
    queue_capacity_ = queue_capacity;
    queue_max_bytes_ = queue_max_bytes;
    frame_max_age_us_ = frame_max_age_us;
}

std::size_t StreamHub::cameras() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return status_.size();
}

std::shared_ptr<FrameQueue> StreamHub::Subscribe(std::uint32_t camera) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (camera >= status_.size()) {
        return {};
    }
    auto queue =
        std::make_shared<FrameQueue>(camera, queue_capacity_, queue_max_bytes_, frame_max_age_us_);
    subscribers_.push_back(queue);
    return queue;
}

void StreamHub::Unsubscribe(const std::shared_ptr<FrameQueue>& queue) {
    if (!queue) {
        return;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    const auto position = std::find(subscribers_.begin(), subscribers_.end(), queue);
    if (position != subscribers_.end()) {
        // 观看端断开后它的追帧次数仍然有意义，累加进总数，避免统计忽然归零。
        closed_resyncs_ += queue->resyncs();
        subscribers_.erase(position);
    }
}

void StreamHub::Publish(std::uint32_t camera, bool key, std::uint64_t capture_us,
                        const std::uint8_t* data, std::size_t size) {
    if (data == nullptr || size == 0 || size > queue_max_bytes_) {
        ResetCamera(camera);
        return;
    }
    EncodedFrame frame;
    frame.camera = camera;
    frame.key = key;
    frame.capture_us = capture_us;
    frame.data.assign(data, data + size);

    // 关键帧才扫一次 SPS/PPS，约每秒一次，代价可以忽略；RTSP 的 SDP 靠它出参数集。
    if (key) {
        std::vector<std::uint8_t> sps;
        std::vector<std::uint8_t> pps;
        ScanParameterSets(data, size, sps, pps);
        if (!sps.empty() || !pps.empty()) {
            std::lock_guard<std::mutex> lock(mutex_);
            if (camera < sps_.size()) {
                if (!sps.empty()) {
                    sps_[camera] = std::move(sps);
                }
                if (!pps.empty()) {
                    pps_[camera] = std::move(pps);
                }
            }
        }
    }

    std::vector<std::shared_ptr<FrameQueue>> targets;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        for (const auto& queue : subscribers_) {
            if (queue->camera() == camera) {
                targets.push_back(queue);
            }
        }
    }
    // 在 hub 锁之外入队：单个慢观看端的锁不许拖住采集线程和其它观看端。
    const auto now = MonotonicUs();
    for (const auto& queue : targets) {
        queue->Push(frame, now);
    }
}

void StreamHub::ResetCamera(std::uint32_t camera) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (camera >= status_.size()) {
        return;
    }
    sps_[camera].clear();
    pps_[camera].clear();
    for (const auto& queue : subscribers_) {
        if (queue->camera() == camera) {
            queue->Reset();
        }
    }
}

void StreamHub::SetStatus(std::uint32_t camera, const CameraStatus& status) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (camera < status_.size()) {
        status_[camera] = status;
    }
}

CameraStatus StreamHub::Status(std::uint32_t camera) const {
    std::lock_guard<std::mutex> lock(mutex_);
    if (camera < status_.size()) {
        return status_[camera];
    }
    return CameraStatus{};
}

bool StreamHub::ParameterSets(std::uint32_t camera, std::vector<std::uint8_t>& sps,
                              std::vector<std::uint8_t>& pps) const {
    std::lock_guard<std::mutex> lock(mutex_);
    if (camera >= sps_.size() || sps_[camera].empty() || pps_[camera].empty()) {
        return false;
    }
    sps = sps_[camera];
    pps = pps_[camera];
    return true;
}

std::uint64_t StreamHub::ResyncTotal() const {
    std::lock_guard<std::mutex> lock(mutex_);
    std::uint64_t total = closed_resyncs_;
    for (const auto& queue : subscribers_) {
        total += queue->resyncs();
    }
    return total;
}

}  // namespace km3::video
