/**
 * @file video_plan.cpp
 * @brief 解析并校验视频配置。
 * @hardware USB UVC 摄像头
 * @note 物理机位由摄像头配置指定。
 */
#include "km3/video/video_plan.hpp"

#include <cctype>
#include <fstream>
#include <regex>
#include <set>
#include <sstream>

#include <nlohmann/json.hpp>

namespace km3::video {

namespace {

using json = nlohmann::json;

constexpr std::uint32_t kMaxCameras = 8;
constexpr std::uint32_t kMaxDimension = 4096;
constexpr std::uint32_t kMaxFps = 60;
constexpr std::uint32_t kMaxBitrateKbps = 20000;
constexpr std::uint32_t kMaxQueueCapacity = 240;
constexpr std::uint32_t kMinPort = 1024;
// 一条 480M 总线的等时预算全部加起来约 24 MB/s，单路超过它一定起不来。
constexpr std::uint64_t kYuyvMaxBytesPerSecond = 24ull * 1000 * 1000;
// UVC 直读的每路等时额度：一个微帧最多传多少字节。USB2.0 的包是 512 字节的倍数，
// 实测 1536 时一条总线只容得下三路，1024 才够四路；取 1024 作默认值。
constexpr std::uint32_t kDefaultUvcPayload = 1024;
constexpr std::uint32_t kMinUvcPayload = 512;
constexpr std::uint32_t kMaxUvcPayload = 3072;

// 取值失败一律回落默认值，由 ValidateVideoPlan 统一报错，解析途中不抛异常。
template <typename T>
T Field(const json& obj, const char* key, const T& fallback) {
    if (!obj.is_object()) {
        return fallback;
    }
    const auto it = obj.find(key);
    if (it == obj.end() || it->is_null()) {
        return fallback;
    }
    try {
        return it->get<T>();
    } catch (const json::exception&) {
        return fallback;
    }
}

// "1920x1080" -> width/height；解析不了就留 0，交给校验拒绝。
void ParseResolution(const json& camera, CameraSpec& spec) {
    spec.width = Field<std::uint32_t>(camera, "width", 0);
    spec.height = Field<std::uint32_t>(camera, "height", 0);
    const std::string text = Field<std::string>(camera, "resolution", "");
    const auto position = text.find('x');
    if (position == std::string::npos) {
        return;
    }
    try {
        spec.width = static_cast<std::uint32_t>(std::stoul(text.substr(0, position)));
        spec.height = static_cast<std::uint32_t>(std::stoul(text.substr(position + 1)));
    } catch (const std::exception&) {
        spec.width = 0;
        spec.height = 0;
    }
}

bool IsAsciiId(const std::string& text) {
    if (text.empty() || text.size() > 32) {
        return false;
    }
    for (const char ch : text) {
        const auto byte = static_cast<unsigned char>(ch);
        if (std::isalnum(byte) != 0 || ch == '_' || ch == '-' || ch == '.') {
            continue;
        }
        return false;
    }
    return true;
}

}  // namespace

Result<VideoPlan> LoadVideoPlanText(const std::string& json_text) {
    json root;
    try {
        root = json::parse(json_text);
    } catch (const json::exception&) {
        return Result<VideoPlan>::Err(ErrorCode::EInvalidConfig);
    }
    if (!root.is_object()) {
        return Result<VideoPlan>::Err(ErrorCode::EInvalidConfig);
    }

    VideoPlan plan;
    const auto section = root.find("video");
    if (section != root.end() && !section->is_object()) {
        // "video" 段写错类型必须报错：静默退化等于"没有摄像头"，最难反查。
        return Result<VideoPlan>::Err(ErrorCode::EInvalidConfig);
    }
    const json video = (section == root.end()) ? json::object() : *section;

    // 传输参数集中在 video.stream，缺省不监听端口。
    const auto stream_it = video.find("stream");
    if (stream_it != video.end() && !stream_it->is_object()) {
        return Result<VideoPlan>::Err(ErrorCode::EInvalidConfig);
    }
    const json stream = (stream_it == video.end()) ? json::object() : *stream_it;
    const auto port = Field<std::uint32_t>(stream, "listen_port", 0);
    if (port > 65535) {
        return Result<VideoPlan>::Err(ErrorCode::EInvalidConfig);
    }
    plan.stream_port = static_cast<std::uint16_t>(port);
    const auto rtsp = Field<std::uint32_t>(stream, "rtsp_port", 0);
    if (rtsp > 65535) {
        return Result<VideoPlan>::Err(ErrorCode::EInvalidConfig);
    }
    plan.rtsp_port = static_cast<std::uint16_t>(rtsp);
    plan.bind_address = Field<std::string>(stream, "bind_address", "");
    plan.max_total_sessions = Field<std::uint32_t>(stream, "max_total_sessions", 0);
    plan.max_sessions_per_camera = Field<std::uint32_t>(stream, "max_sessions_per_camera", 1);
    plan.session_ttl_ms = Field<std::uint32_t>(stream, "session_ttl_ms", 60000);
    plan.first_frame_timeout_ms = Field<std::uint32_t>(stream, "first_frame_timeout_ms", 5000);
    plan.queue_capacity = Field<std::uint32_t>(stream, "queue_capacity", plan.queue_capacity);
    plan.queue_max_bytes = Field<std::uint32_t>(stream, "queue_max_bytes", plan.queue_max_bytes);
    plan.frame_max_age_ms = Field<std::uint32_t>(stream, "frame_max_age_ms", plan.frame_max_age_ms);
    plan.rtsp_send_timeout_ms =
        Field<std::uint32_t>(stream, "rtsp_send_timeout_ms", plan.rtsp_send_timeout_ms);
    plan.rtsp_send_buffer_bytes =
        Field<std::uint32_t>(stream, "rtsp_send_buffer_bytes", plan.rtsp_send_buffer_bytes);
    plan.catalog_valid_for_ms = Field<std::uint32_t>(stream, "catalog_valid_for_ms", 5000);
    const auto uvc_payload = Field<std::uint32_t>(stream, "uvc_payload", kDefaultUvcPayload);
    if (uvc_payload < kMinUvcPayload || uvc_payload > kMaxUvcPayload ||
        uvc_payload % 512 != 0) {
        return Result<VideoPlan>::Err(ErrorCode::EInvalidConfig);
    }

    const auto cameras = video.find("cameras");
    if (cameras != video.end()) {
        if (!cameras->is_array()) {
            return Result<VideoPlan>::Err(ErrorCode::EInvalidConfig);
        }
        std::uint32_t ordinal = 0;
        for (const auto& camera : *cameras) {
            if (!camera.is_object()) {
                return Result<VideoPlan>::Err(ErrorCode::EInvalidConfig);
            }
            CameraSpec spec;
            spec.id = Field<std::string>(camera, "id", "");
            spec.label = Field<std::string>(camera, "label", spec.id);
            spec.position = Field<std::string>(camera, "position", "");
            spec.device = Field<std::string>(camera, "device", "");
            if (spec.device.empty()) {
                spec.device = Field<std::string>(camera, "device_node", "");
            }
            const auto usb_port = camera.find("usb_port_path");
            if (usb_port != camera.end()) {
                if (!usb_port->is_string() || usb_port->get_ref<const std::string&>().empty()) {
                    return Result<VideoPlan>::Err(ErrorCode::EInvalidConfig);
                }
                spec.usb_port_path = usb_port->get<std::string>();
                if (camera.contains("index")) {
                    return Result<VideoPlan>::Err(ErrorCode::EInvalidConfig);
                }
            }
            spec.index = Field<std::uint32_t>(camera, "index", ordinal);
            ParseResolution(camera, spec);
            spec.fps = Field<std::uint32_t>(camera, "fps", 0);
            spec.bitrate_kbps = Field<std::uint32_t>(camera, "bitrate_kbps", 0);
            spec.gop = Field<std::uint32_t>(camera, "gop", 0);
            spec.pixel_format = Field<std::string>(camera, "pixel_format", "MJPG");
            const std::string source = Field<std::string>(camera, "source", "v4l2");
            if (source == "test") {
                spec.source = SourceKind::TestPattern;
            } else if (source == "v4l2") {
                spec.source = SourceKind::V4l2;
            } else if (source == "uvc") {
                spec.source = SourceKind::Uvc;
            } else {
                return Result<VideoPlan>::Err(ErrorCode::EInvalidConfig);
            }
            // 同一条 480M 控制器上的等时带宽是共享的，允许按路指定 payload：
            // 挤在一条总线上的几路用小包长，其余路沿用 stream 段的默认值。
            const auto camera_payload = Field<std::uint32_t>(camera, "uvc_payload", uvc_payload);
            if (camera_payload < kMinUvcPayload || camera_payload > kMaxUvcPayload ||
                camera_payload % 512 != 0) {
                return Result<VideoPlan>::Err(ErrorCode::EInvalidConfig);
            }
            spec.uvc_payload = camera_payload;
            if (spec.label.empty()) {
                spec.label = spec.id;
            }
            plan.cameras.push_back(std::move(spec));
            ++ordinal;
        }
    }

    const Status status = ValidateVideoPlan(plan);
    if (!status.ok()) {
        return Result<VideoPlan>::Err(status.code());
    }
    return Result<VideoPlan>::Ok(std::move(plan));
}

Result<VideoPlan> LoadVideoPlanFile(const std::string& path) {
    std::ifstream input(path);
    if (!input) {
        return Result<VideoPlan>::Err(ErrorCode::ENotFound);
    }
    std::stringstream buffer;
    buffer << input.rdbuf();
    return LoadVideoPlanText(buffer.str());
}

Status ValidateVideoPlan(const VideoPlan& plan) {
    if (plan.cameras.size() > kMaxCameras) {
        return Status(ErrorCode::EInvalidConfig);
    }
    if (plan.stream_port != 0 && plan.stream_port < kMinPort) {
        return Status(ErrorCode::EInvalidConfig);
    }
    if (plan.rtsp_port != 0 && plan.rtsp_port < kMinPort) {
        return Status(ErrorCode::EInvalidConfig);
    }
    if (plan.queue_capacity == 0 || plan.queue_capacity > kMaxQueueCapacity) {
        return Status(ErrorCode::EInvalidConfig);
    }
    if (plan.queue_max_bytes < 16384 || plan.queue_max_bytes > 4194304 ||
        plan.frame_max_age_ms < 50 || plan.frame_max_age_ms > 2000 ||
        plan.rtsp_send_timeout_ms < 20 || plan.rtsp_send_timeout_ms > plan.frame_max_age_ms ||
        plan.rtsp_send_buffer_bytes < 16384 || plan.rtsp_send_buffer_bytes > 262144) {
        return Status(ErrorCode::EInvalidConfig);
    }
    if (plan.session_ttl_ms == 0 || plan.first_frame_timeout_ms == 0) {
        return Status(ErrorCode::EInvalidConfig);
    }
    if (plan.catalog_valid_for_ms == 0) {
        return Status(ErrorCode::EInvalidConfig);
    }
    // 要开会话服务就必须显式给出并发预算：这个值直接决定编码器和带宽，
    // 不给默认值，免得"以为只有一路"却把六路同时打开。
    if (plan.stream_port != 0 && plan.max_total_sessions == 0) {
        return Status(ErrorCode::EInvalidConfig);
    }
    if (plan.max_sessions_per_camera == 0) {
        return Status(ErrorCode::EInvalidConfig);
    }

    std::set<std::string> seen;
    std::set<std::string> seen_ports;
    static const std::regex usb_port_format(
        "[A-Za-z0-9_.-]+:[123]:[1-9][0-9]{0,2}(\\.[1-9][0-9]{0,2}){0,6}");
    for (const auto& camera : plan.cameras) {
        if (!IsAsciiId(camera.id) || !seen.insert(camera.id).second) {
            return Status(ErrorCode::EInvalidConfig);
        }
        if (!camera.usb_port_path.empty() &&
            (camera.source == SourceKind::TestPattern || !camera.device.empty() ||
             camera.usb_port_path.size() > 120 ||
             !std::regex_match(camera.usb_port_path, usb_port_format) ||
             !seen_ports.insert(camera.usb_port_path).second)) {
            return Status(ErrorCode::EInvalidConfig);
        }
        if (camera.width == 0 || camera.height == 0) {
            return Status(ErrorCode::EInvalidConfig);
        }
        if (camera.width > kMaxDimension || camera.height > kMaxDimension) {
            return Status(ErrorCode::EInvalidConfig);
        }
        if (camera.fps == 0 || camera.fps > kMaxFps) {
            return Status(ErrorCode::EInvalidConfig);
        }
        if (camera.bitrate_kbps == 0 || camera.bitrate_kbps > kMaxBitrateKbps) {
            return Status(ErrorCode::EInvalidConfig);
        }
        if (camera.gop > kMaxFps * 10) {
            return Status(ErrorCode::EInvalidConfig);
        }
        if (camera.source == SourceKind::V4l2 && camera.pixel_format != "MJPG" &&
            camera.pixel_format != "YUYV") {
            // 框架允许 MJPEG 或摄像头内 H.264；YUYV 是拿分辨率换并发路数的备选。
            // 见 设备端程序架构.md §2.3.2「视频参数与带宽」。
            return Status(ErrorCode::EInvalidConfig);
        }
        if (camera.source == SourceKind::V4l2 && camera.pixel_format == "YUYV") {
            // 未压缩格式按 宽×高×2×帧率 占等时额度，超过整条总线预算的单路永远起不来。
            const std::uint64_t bytes_per_second =
                static_cast<std::uint64_t>(camera.width) * camera.height * 2 * camera.fps;
            if (bytes_per_second > kYuyvMaxBytesPerSecond) {
                return Status(ErrorCode::EInvalidConfig);
            }
        }
        if (camera.source == SourceKind::Uvc && camera.pixel_format != "MJPG") {
            // 直读只取 MJPG 帧，libuvc 拿不到未压缩流。
            return Status(ErrorCode::EInvalidConfig);
        }
    }
    return Status::Ok();
}

}  // namespace km3::video
