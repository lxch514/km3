/**
 * @file video_session.cpp
 * @brief 会话登记表实现。
 * @hardware 无
 * @note 过期判定用调用方传入的单调毫秒，不用墙上时钟：板上启动早期 RTC 可能还没同步。
 */
#include "km3/video/video_session.hpp"

#include <sys/random.h>

#include <array>
#include <cerrno>

namespace km3::video {

namespace {

std::string NewSessionId() {
    std::array<unsigned char, 16> entropy{};
    std::size_t offset = 0;
    while (offset < entropy.size()) {
        const auto got = ::getrandom(entropy.data() + offset, entropy.size() - offset, GRND_NONBLOCK);
        if (got < 0 && errno == EINTR) {
            continue;
        }
        if (got <= 0) {
            return {};
        }
        offset += static_cast<std::size_t>(got);
    }
    constexpr char digits[] = "0123456789abcdef";
    std::string id;
    id.reserve(2 * entropy.size());
    for (const auto byte : entropy) {
        id.push_back(digits[byte >> 4]);
        id.push_back(digits[byte & 0x0f]);
    }
    return id;
}

}  // namespace

SessionRegistry::SessionRegistry(std::uint32_t max_sessions, std::uint32_t max_per_camera,
                                 std::uint32_t ttl_ms)
    : max_sessions_(max_sessions), max_per_camera_(max_per_camera), ttl_ms_(ttl_ms) {}

bool SessionRegistry::Expired(const SessionInfo& info, std::uint64_t now_ms) const {
    return ttl_ms_ != 0 && now_ms >= info.expires_ms;
}

Result<std::string> SessionRegistry::Open(std::uint64_t now_ms, const std::string& camera_id,
                                          std::uint32_t camera_index,
                                          const std::string& profile_id) {
    if (camera_id.empty() || profile_id.empty()) {
        return Result<std::string>::Err(ErrorCode::EInvalidRequest);
    }
    std::lock_guard<std::mutex> lock(mutex_);
    std::uint32_t same_camera = 0;
    for (auto it = sessions_.begin(); it != sessions_.end();) {
        if (Expired(it->second, now_ms)) {
            it = sessions_.erase(it);
            continue;
        }
        if (it->second.camera_index == camera_index) {
            ++same_camera;
        }
        ++it;
    }
    if (max_sessions_ != 0 && sessions_.size() >= max_sessions_) {
        return Result<std::string>::Err(ErrorCode::EDeviceBusy);
    }
    if (max_per_camera_ != 0 && same_camera >= max_per_camera_) {
        return Result<std::string>::Err(ErrorCode::EDeviceBusy);
    }
    SessionInfo info;
    info.id = NewSessionId();
    if (info.id.empty() || sessions_.count(info.id) != 0) {
        return Result<std::string>::Err(ErrorCode::EInternal);
    }
    info.camera_id = camera_id;
    info.camera_index = camera_index;
    info.profile_id = profile_id;
    info.state = SessionState::Opening;
    info.opened_ms = now_ms;
    info.expires_ms = now_ms + ttl_ms_;
    info.touched_ms = now_ms;
    const std::string id = info.id;
    sessions_.emplace(id, std::move(info));
    ++total_opened_;
    return Result<std::string>::Ok(id);
}

Result<SessionInfo> SessionRegistry::Find(const std::string& id, std::uint64_t now_ms) {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto position = sessions_.find(id);
    if (position == sessions_.end()) {
        return Result<SessionInfo>::Err(ErrorCode::ENotFound);
    }
    if (Expired(position->second, now_ms)) {
        sessions_.erase(position);
        return Result<SessionInfo>::Err(ErrorCode::ENotFound);
    }
    return Result<SessionInfo>::Ok(position->second);
}

bool SessionRegistry::Claim(const std::string& id, std::uint64_t now_ms) {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto position = sessions_.find(id);
    if (position == sessions_.end() || Expired(position->second, now_ms) ||
        position->second.claimed) {
        return false;
    }
    position->second.claimed = true;
    return true;
}

bool SessionRegistry::MarkPlaying(const std::string& id, std::uint64_t now_ms) {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto position = sessions_.find(id);
    if (position == sessions_.end() || Expired(position->second, now_ms) ||
        !position->second.claimed) {
        return false;
    }
    position->second.state = SessionState::Playing;
    position->second.touched_ms = now_ms;
    return true;
}

bool SessionRegistry::Touch(const std::string& id, std::uint64_t now_ms,
                            std::uint64_t frames_sent) {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto position = sessions_.find(id);
    if (position == sessions_.end()) {
        return false;
    }
    if (Expired(position->second, now_ms)) {
        sessions_.erase(position);
        return false;
    }
    auto& info = position->second;
    // 只有播放中的新帧成功送出才续期；RTSP 轮询也会调用 Touch。
    if (info.state == SessionState::Playing && frames_sent > info.frames_sent) {
        info.expires_ms = now_ms + ttl_ms_;
    }
    info.touched_ms = now_ms;
    info.frames_sent = frames_sent;
    return true;
}

bool SessionRegistry::Release(const std::string& id) {
    std::lock_guard<std::mutex> lock(mutex_);
    sessions_.erase(id);
    return true;
}

std::vector<std::string> SessionRegistry::Expire(std::uint64_t now_ms) {
    std::vector<std::string> expired;
    std::lock_guard<std::mutex> lock(mutex_);
    for (auto it = sessions_.begin(); it != sessions_.end();) {
        if (Expired(it->second, now_ms)) {
            expired.push_back(it->first);
            it = sessions_.erase(it);
        } else {
            ++it;
        }
    }
    return expired;
}

std::uint32_t SessionRegistry::ActiveForCamera(std::uint32_t camera_index) const {
    std::lock_guard<std::mutex> lock(mutex_);
    std::uint32_t count = 0;
    for (const auto& entry : sessions_) {
        if (entry.second.camera_index == camera_index) {
            ++count;
        }
    }
    return count;
}

std::size_t SessionRegistry::active() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return sessions_.size();
}

std::uint64_t SessionRegistry::total_opened() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return total_opened_;
}

std::vector<SessionInfo> SessionRegistry::List() const {
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<SessionInfo> list;
    list.reserve(sessions_.size());
    for (const auto& entry : sessions_) {
        list.push_back(entry.second);
    }
    return list;
}

}  // namespace km3::video
