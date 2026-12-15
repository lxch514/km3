#pragma once
/**
 * @file video_session.hpp
 * @brief 视频会话登记表：并发准入、连接占用、固定有效期及释放。
 * @note 会话标识为单路访问凭据，会话期限在申请时固定。
 */
#include <cstdint>
#include <map>
#include <mutex>
#include <string>
#include <vector>

#include "km3/result.hpp"
#include "km3/video/video_types.hpp"

namespace km3::video {

struct SessionInfo {
    std::string id;
    std::string camera_id;
    std::uint32_t camera_index = 0;
    std::string profile_id;
    SessionState state = SessionState::Opening;
    std::uint64_t opened_ms = 0;
    std::uint64_t expires_ms = 0;
    std::uint64_t touched_ms = 0;
    std::uint64_t frames_sent = 0;
    bool claimed = false;
};

class SessionRegistry {
public:
    SessionRegistry(std::uint32_t max_sessions, std::uint32_t max_per_camera,
                    std::uint32_t ttl_ms);

    // 满员或单相机已达上限返回 EDeviceBusy；参数非法返回 EInvalidRequest。
    Result<std::string> Open(std::uint64_t now_ms, const std::string& camera_id,
                             std::uint32_t camera_index, const std::string& profile_id);

    // 未知、已释放或已过期返回 ENotFound；过期项顺手回收。
    Result<SessionInfo> Find(const std::string& id, std::uint64_t now_ms);

    // 一条会话只允许一个 RTSP 连接占用。
    bool Claim(const std::string& id, std::uint64_t now_ms);

    // 首帧发出后调用。
    bool MarkPlaying(const std::string& id, std::uint64_t now_ms);

    // 记录流量；不延长有效期。会话失效返回 false。
    bool Touch(const std::string& id, std::uint64_t now_ms, std::uint64_t frames_sent);

    // 幂等：重复释放返回 true，不产生错误。
    bool Release(const std::string& id);

    // 回收超时会话，返回被回收的 id。
    std::vector<std::string> Expire(std::uint64_t now_ms);

    // 某一路相机当前占用的会话数，用于目录里的 busy 判定。
    std::uint32_t ActiveForCamera(std::uint32_t camera_index) const;

    std::size_t active() const;
    std::uint64_t total_opened() const;
    std::vector<SessionInfo> List() const;

private:
    bool Expired(const SessionInfo& info, std::uint64_t now_ms) const;

    mutable std::mutex mutex_;
    std::map<std::string, SessionInfo> sessions_;
    std::uint32_t max_sessions_;
    std::uint32_t max_per_camera_;
    std::uint32_t ttl_ms_;
    std::uint64_t total_opened_ = 0;
};

}  // namespace km3::video
