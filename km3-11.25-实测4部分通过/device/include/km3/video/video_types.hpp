#pragma once
/**
 * @file video_types.hpp
 * @brief 多摄像头模块的公共类型：摄像头描述、档位、运行状态与会话状态。
 * @hardware TL3588 + USB(UVC/MJPG) 摄像头 + RK MPP 硬件 H.264 编码
 * @note 只放可在主机上独立编译与测试的类型，不引用 GStreamer / socket / protobuf。
 *       状态取值与 km3.proto 的 CameraCapability.state、SessionState 保持一致。
 */
#include <cstdint>
#include <string>
#include <vector>

namespace km3::video {

// 采集来源。Uvc 走 libuvc 直接读，能自己限死每路等时额度——v4l2src 取驱动报的
// Alt setting，这款摄像头的 MJPG 无论分辨率都报 3072，一条 480M 总线只跑得动一路。
// TestPattern 只用于没有摄像头时自测模块，必须在状态里明确标出。
enum class SourceKind { V4l2, Uvc, TestPattern };

// 一台摄像头的静态描述。core 字段名与 config.cpp 的 video.cameras[] 同名同义。
struct CameraSpec {
    std::string id;              // 稳定 camera_id（ASCII），业务身份，不用 /dev/videoN
    std::string label;           // 显示名，缺省取 id
    std::string position;        // 安装位置
    std::string device;          // 显式 /dev/videoN；空表示按 USB 拓扑序号解析
    std::string usb_port_path;   // 控制器:USB代次:端口链
    std::uint32_t index = 0;     // 自动解析时取第几个 UVC 节点
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    std::uint32_t fps = 0;
    std::uint32_t bitrate_kbps = 0;
    std::uint32_t gop = 0;       // 0 表示取 fps（约 1 秒一个关键帧）
    std::string pixel_format;    // MJPG（默认）或 YUYV
    std::uint32_t uvc_payload = 1024;   // UVC 直读时每路等时额度上限（字节/微帧）
    SourceKind source = SourceKind::V4l2;
};

// 视频进程的完整运行计划，来自 device.json 的 video 段。
struct VideoPlan {
    std::vector<CameraSpec> cameras;
    std::uint16_t rtsp_port = 0;            // 0 表示不启动 RTSP 推流
    std::uint16_t stream_port = 0;          // 0 表示不启动会话端点
    std::string bind_address;
    std::uint32_t max_total_sessions = 0;
    std::uint32_t max_sessions_per_camera = 1;
    std::uint32_t session_ttl_ms = 60000;
    std::uint32_t first_frame_timeout_ms = 5000;
    std::uint32_t queue_capacity = 8;
    std::uint32_t queue_max_bytes = 524288;
    std::uint32_t frame_max_age_ms = 250;
    std::uint32_t rtsp_send_timeout_ms = 120;
    std::uint32_t rtsp_send_buffer_bytes = 65536;
    std::uint32_t catalog_valid_for_ms = 5000;
};

// 会话状态机。只有真的收到并解出首帧之后才允许进入 Playing。
enum class SessionState { Opening, Playing, Reconnecting, Ended, Failed };

const char* ToString(SessionState state);

// 相机状态，取值与 km3.proto 的 CameraCapability.state 注释一致。
enum class CameraState { Offline, Available, Busy, Fault, Unsupported };

const char* ToString(CameraState state);

// 一路相机的运行时状态，由采集线程写、由目录与状态查询读。
struct CameraStatus {
    CameraState state = CameraState::Offline;
    bool source_online = false;
    bool encoding = false;
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    std::uint32_t fps = 0;
    double source_mbps = 0.0;
    double encoded_mbps = 0.0;
    std::uint64_t frames = 0;
    std::uint64_t bytes = 0;
    std::uint64_t restarts = 0;
    std::uint64_t last_output_ms = 0;
    std::string node;
    std::string error;
};

// profile_id 由生效参数生成，客户端按 id 申请，不按数组顺序猜。
std::string MakeProfileId(const CameraSpec& spec);

}  // namespace km3::video
