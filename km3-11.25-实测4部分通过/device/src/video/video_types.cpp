/**
 * @file video_types.cpp
 * @brief 视频类型的字符串化与 profile 命名。
 * @hardware 无
 * @note profile_id 由生效参数生成，客户端按 id 申请；改名会破坏已保存的客户端配置。
 */
#include "km3/video/video_types.hpp"

namespace km3::video {

const char* ToString(SessionState state) {
    switch (state) {
        case SessionState::Opening:
            return "opening";
        case SessionState::Playing:
            return "playing";
        case SessionState::Reconnecting:
            return "reconnecting";
        case SessionState::Ended:
            return "ended";
        case SessionState::Failed:
            return "failed";
    }
    return "unknown";
}

const char* ToString(CameraState state) {
    switch (state) {
        case CameraState::Offline:
            return "offline";
        case CameraState::Available:
            return "available";
        case CameraState::Busy:
            return "busy";
        case CameraState::Fault:
            return "fault";
        case CameraState::Unsupported:
            return "unsupported";
    }
    return "unknown";
}

std::string MakeProfileId(const CameraSpec& spec) {
    return std::to_string(spec.width) + "x" + std::to_string(spec.height) + "p" +
           std::to_string(spec.fps) + "_h264";
}

}  // namespace km3::video
