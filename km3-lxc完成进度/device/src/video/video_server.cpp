/**
 * @file video_server.cpp
 * @brief 视频会话端点的 HTTP 实现：相机目录、会话申请/释放。
 * @hardware 无（板端网口/无线链路）
 * @note HTTP 提供目录和会话管理，媒体走 RTSP 交织连接。
 */
#include "km3/video/video_server.hpp"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <ctime>

#include <nlohmann/json.hpp>

#include "km3/clock.hpp"
#include "km3/error_code.hpp"
#include "video_socket.hpp"

namespace km3::video {

namespace {

using json = nlohmann::json;

constexpr std::size_t kMaxRequestBytes = 4096;
constexpr std::uint64_t kSendTimeoutUs = 2000000;
constexpr std::uint64_t kReadTimeoutUs = 2000000;
constexpr int kPollTimeoutMs = 200;
// 媒体协议名与 上位机与视频接口规范.md §6.1 的 profile.transport 取值一致。
constexpr const char* kStreamTransport = "rtsp";

const char* ReasonText(int status) {
    switch (status) {
        case 200:
            return "OK";
        case 400:
            return "Bad Request";
        case 404:
            return "Not Found";
        case 405:
            return "Method Not Allowed";
        case 503:
            return "Service Unavailable";
        default:
            return "Error";
    }
}

std::vector<std::string> SplitPath(const std::string& path) {
    std::vector<std::string> parts;
    std::string current;
    for (const char ch : path) {
        if (ch == '/') {
            if (!current.empty()) {
                parts.push_back(current);
                current.clear();
            }
            continue;
        }
        current.push_back(ch);
    }
    if (!current.empty()) {
        parts.push_back(current);
    }
    return parts;
}

std::string FormatRfc3339(std::uint64_t epoch_us) {
    const std::time_t seconds = static_cast<std::time_t>(epoch_us / 1000000ULL);
    std::tm utc = {};
    ::gmtime_r(&seconds, &utc);
    char text[32] = {};
    std::strftime(text, sizeof(text), "%Y-%m-%dT%H:%M:%SZ", &utc);
    return std::string(text);
}

// 把单调时钟的剩余有效期折算成墙钟时刻，避免 RTC 未同步时算出离谱时间。
std::string DeadlineToRfc3339(std::uint64_t now_mono_ms, std::uint64_t expires_mono_ms) {
    const std::uint64_t now_wall_ms = WallClockUs() / 1000ULL;
    const std::uint64_t remain = expires_mono_ms > now_mono_ms ? expires_mono_ms - now_mono_ms : 0;
    return FormatRfc3339((now_wall_ms + remain) * 1000ULL);
}

json ProfileJson(const CameraSpec& spec, const std::string& profile_id) {
    json profile;
    profile["profile_id"] = profile_id;
    profile["width"] = spec.width;
    profile["height"] = spec.height;
    profile["fps"] = spec.fps;
    profile["bitrate_kbps"] = spec.bitrate_kbps;
    profile["codec"] = "h264";
    profile["transport"] = kStreamTransport;
    return profile;
}

// 路径里的设备标识必须与本机一致，不接受跨设备请求。
bool DeviceMatches(const std::vector<std::string>& parts, const std::string& device_id) {
    return parts.size() >= 5 && parts[0] == "api" && parts[1] == "v1" && parts[2] == "devices" &&
           parts[3] == device_id;
}

}  // namespace

VideoServer::VideoServer(const VideoPlan& plan, StreamHub& hub, SessionRegistry& sessions,
                         std::string device_id, std::string boot_id)
    : plan_(plan),
      hub_(hub),
      sessions_(sessions),
      device_id_(std::move(device_id)),
      boot_id_(std::move(boot_id)) {}

VideoServer::~VideoServer() {
    Stop();
}

bool VideoServer::Start(std::string& error) {
    if (running_.load()) {
        return true;
    }
    if (plan_.stream_port == 0) {
        error = "未配置 video.stream.listen_port，会话服务不启动";
        return false;
    }
    listen_fd_ = ::socket(AF_INET, SOCK_STREAM, 0);
    if (listen_fd_ < 0) {
        error = std::string("socket 失败: ") + std::strerror(errno);
        return false;
    }
    int reuse = 1;
    ::setsockopt(listen_fd_, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse));

    sockaddr_in address = {};
    address.sin_family = AF_INET;
    address.sin_port = htons(plan_.stream_port);
    if (plan_.bind_address.empty() || ::inet_pton(AF_INET, plan_.bind_address.c_str(),
                                                  &address.sin_addr) != 1) {
        address.sin_addr.s_addr = htonl(INADDR_ANY);
    }
    if (::bind(listen_fd_, reinterpret_cast<sockaddr*>(&address), sizeof(address)) < 0) {
        error = std::string("bind 失败: ") + std::strerror(errno);
        ::close(listen_fd_);
        listen_fd_ = -1;
        return false;
    }
    if (::listen(listen_fd_, 8) < 0) {
        error = std::string("listen 失败: ") + std::strerror(errno);
        ::close(listen_fd_);
        listen_fd_ = -1;
        return false;
    }
    port_ = plan_.stream_port;
    running_.store(true);
    accept_thread_ = std::thread([this] { AcceptLoop(); });
    std::fprintf(stderr, "km3-video: 会话端点监听 %s:%u（并发上限 %u）\n",
                 plan_.bind_address.empty() ? "0.0.0.0" : plan_.bind_address.c_str(),
                 static_cast<unsigned>(port_),
                 static_cast<unsigned>(plan_.max_total_sessions));
    return true;
}

void VideoServer::Stop() {
    if (!running_.exchange(false)) {
        return;
    }
    if (accept_thread_.joinable()) {
        accept_thread_.join();
    }
    StopAllConnections();
    if (listen_fd_ >= 0) {
        ::close(listen_fd_);
        listen_fd_ = -1;
    }
}

void VideoServer::StopAllConnections() {
    {
        std::lock_guard<std::mutex> lock(connections_mutex_);
        for (const int fd : active_fds_) {
            ::shutdown(fd, SHUT_RDWR);
        }
    }
    for (auto& connection : connections_) {
        if (connection->worker.joinable()) {
            connection->worker.join();
        }
    }
    connections_.clear();
    active_fds_.clear();
}

void VideoServer::AcceptLoop() {
    while (running_.load()) {
        pollfd descriptor = {};
        descriptor.fd = listen_fd_;
        descriptor.events = POLLIN;
        const int ready = ::poll(&descriptor, 1, kPollTimeoutMs);
        ReapFinished();
        if (ready <= 0) {
            continue;
        }
        const int fd = ::accept(listen_fd_, nullptr, nullptr);
        if (fd < 0) {
            continue;
        }
        auto connection = std::make_unique<Connection>();
        Connection* handle = connection.get();
        {
            std::lock_guard<std::mutex> lock(connections_mutex_);
            if (active_fds_.size() >= 2U * plan_.max_total_sessions + 8U) {
                ::close(fd);
                continue;
            }
            active_fds_.push_back(fd);
            connections_.push_back(std::move(connection));
        }
        handle->worker = std::thread([this, fd, handle] {
            Serve(fd);
            {
                std::lock_guard<std::mutex> lock(connections_mutex_);
                for (auto it = active_fds_.begin(); it != active_fds_.end(); ++it) {
                    if (*it == fd) {
                        active_fds_.erase(it);
                        break;
                    }
                }
                ::close(fd);
            }
            handle->done.store(true);
        });
    }
}

void VideoServer::ReapFinished() {
    std::lock_guard<std::mutex> lock(connections_mutex_);
    for (auto it = connections_.begin(); it != connections_.end();) {
        if ((*it)->done.load()) {
            if ((*it)->worker.joinable()) {
                (*it)->worker.join();
            }
            it = connections_.erase(it);
        } else {
            ++it;
        }
    }
}

bool VideoServer::ReadRequest(int fd, Request& request) {
    std::string buffer;
    char chunk[512];
    const auto deadline = MonotonicUs() + kReadTimeoutUs;
    while (buffer.size() < kMaxRequestBytes && WaitSocketUntil(fd, POLLIN, deadline)) {
        const auto limit = std::min(sizeof(chunk), kMaxRequestBytes - buffer.size());
        const ssize_t read_size = ::recv(fd, chunk, limit, MSG_DONTWAIT);
        if (read_size <= 0) {
            return false;
        }
        buffer.append(chunk, static_cast<std::size_t>(read_size));
        const auto header_end = buffer.find("\r\n\r\n");
        if (header_end == std::string::npos) {
            continue;
        }
        std::size_t content_length = 0;
        const std::string headers = buffer.substr(0, header_end);
        const auto position = headers.find("Content-Length:");
        if (position != std::string::npos) {
            content_length = static_cast<std::size_t>(
                std::strtoul(headers.c_str() + position + 15, nullptr, 10));
        }
        if (content_length > kMaxRequestBytes - (header_end + 4)) {
            return false;
        }
        if (buffer.size() < header_end + 4 + content_length) {
            continue;
        }
        const auto line_end = buffer.find("\r\n");
        const std::string line = buffer.substr(0, line_end);
        const auto first_space = line.find(' ');
        const auto second_space = line.find(' ', first_space + 1);
        if (first_space == std::string::npos || second_space == std::string::npos) {
            return false;
        }
        request.method = line.substr(0, first_space);
        request.path = line.substr(first_space + 1, second_space - first_space - 1);
        const auto query = request.path.find('?');
        if (query != std::string::npos) {
            request.path.resize(query);
        }
        const auto host = headers.find("Host:");
        if (host != std::string::npos) {
            const auto start = headers.find_first_not_of(' ', host + 5);
            const auto end = headers.find("\r\n", start);
            if (start != std::string::npos) {
                request.host = headers.substr(start, end == std::string::npos ? end : end - start);
            }
        }
        request.body = buffer.substr(header_end + 4, content_length);
        return true;
    }
    return false;
}

void VideoServer::Serve(int fd) {
    Request request;
    if (!ReadRequest(fd, request)) {
        return;
    }
    const auto parts = SplitPath(request.path);

    if (parts.size() == 5 && DeviceMatches(parts, device_id_) && parts[4] == "cameras") {
        if (request.method != "GET") {
            SendError(fd, 405, km3::ToString(ErrorCode::EInvalidRequest), false, "仅支持 GET");
            return;
        }
        SendCatalog(fd, request);
        return;
    }
    if (parts.size() == 5 && DeviceMatches(parts, device_id_) && parts[4] == "video-sessions") {
        if (request.method != "POST") {
            SendError(fd, 405, km3::ToString(ErrorCode::EInvalidRequest), false, "仅支持 POST");
            return;
        }
        OpenSession(fd, request);
        return;
    }
    if (parts.size() == 6 && DeviceMatches(parts, device_id_) && parts[4] == "video-sessions") {
        if (request.method != "DELETE") {
            SendError(fd, 405, km3::ToString(ErrorCode::EInvalidRequest), false, "仅支持 DELETE");
            return;
        }
        ReleaseSession(fd, parts[5]);
        return;
    }
    SendError(fd, 404, km3::ToString(ErrorCode::ENotFound), false, "未知路径");
}

bool VideoServer::SendText(int fd, int status, const char* reason, const char* content_type,
                           const std::string& body) {
    char header[320] = {};
    const int length = std::snprintf(header, sizeof(header),
                                     "HTTP/1.1 %d %s\r\nContent-Type: %s\r\n"
                                     "Content-Length: %zu\r\nCache-Control: no-store\r\n"
                                     "Connection: close\r\n\r\n",
                                     status, reason, content_type, body.size());
    if (length <= 0 || static_cast<std::size_t>(length) >= sizeof(header)) {
        return false;
    }
    std::string payload(header, static_cast<std::size_t>(length));
    payload += body;
    return WriteSocketUntil(fd, payload.data(), payload.size(), MonotonicUs() + kSendTimeoutUs);
}

void VideoServer::SendError(int fd, int status, const std::string& error_code, bool retryable,
                            const std::string& message) {
    json body;
    body["state"] = "failed";
    body["error_code"] = error_code;
    body["retryable"] = retryable;
    body["message"] = message;
    SendText(fd, status, ReasonText(status), "application/json", body.dump());
}

void VideoServer::SendCatalog(int fd, const Request& request) {
    (void)request;
    json root;
    root["device_id"] = device_id_;
    root["boot_id"] = boot_id_;
    root["schema_version"] = 1;
    root["generated_at"] = FormatRfc3339(WallClockUs());
    root["valid_for_ms"] = plan_.catalog_valid_for_ms;
    root["max_total_sessions"] = plan_.max_total_sessions;

    json cameras = json::array();
    for (std::size_t index = 0; index < plan_.cameras.size(); ++index) {
        const CameraSpec& spec = plan_.cameras[index];
        const CameraStatus status = hub_.Status(static_cast<std::uint32_t>(index));
        const std::uint32_t used = sessions_.ActiveForCamera(static_cast<std::uint32_t>(index));
        CameraState state = status.state;
        std::string error_code = "";
        if (state == CameraState::Available && plan_.max_sessions_per_camera != 0 &&
            used >= plan_.max_sessions_per_camera) {
            state = CameraState::Busy;
        }
        if (state == CameraState::Offline) {
            error_code = km3::ToString(ErrorCode::EDeviceOffline);
        } else if (state == CameraState::Fault) {
            error_code = km3::ToString(ErrorCode::EDeviceError);
        } else if (state == CameraState::Busy) {
            error_code = km3::ToString(ErrorCode::EDeviceBusy);
        } else if (state == CameraState::Unsupported) {
            error_code = km3::ToString(ErrorCode::EIncompatibleVersion);
        }

        json entry;
        entry["camera_id"] = spec.id;
        entry["label"] = spec.label;
        entry["position"] = spec.position;
        entry["state"] = ToString(state);
        entry["error_code"] = error_code;
        entry["max_sessions"] = plan_.max_sessions_per_camera;
        // 只有真的跑起来才有档位；离线时不发 profile，避免客户端把档位当承诺。
        if (status.encoding) {
            entry["profiles"] = json::array({ProfileJson(spec, MakeProfileId(spec))});
        } else {
            entry["profiles"] = json::array();
        }
        cameras.push_back(std::move(entry));
    }
    root["cameras"] = std::move(cameras);
    SendText(fd, 200, ReasonText(200), "application/json", root.dump());
}

void VideoServer::OpenSession(int fd, const Request& request) {
    json body;
    try {
        body = json::parse(request.body);
    } catch (const json::exception&) {
        SendError(fd, 400, km3::ToString(ErrorCode::EInvalidRequest), false, "请求体不是 JSON");
        return;
    }
    if (!body.is_object()) {
        SendError(fd, 400, km3::ToString(ErrorCode::EInvalidRequest), false, "请求体不是对象");
        return;
    }
    const std::string camera_id = body.value("camera_id", std::string());
    const std::string profile_id = body.value("profile_id", std::string());
    if (camera_id.empty() || profile_id.empty()) {
        SendError(fd, 400, km3::ToString(ErrorCode::EInvalidRequest), false,
                  "缺少 camera_id 或 profile_id");
        return;
    }

    std::size_t index = plan_.cameras.size();
    for (std::size_t i = 0; i < plan_.cameras.size(); ++i) {
        if (plan_.cameras[i].id == camera_id) {
            index = i;
            break;
        }
    }
    if (index == plan_.cameras.size()) {
        SendError(fd, 404, km3::ToString(ErrorCode::ENotFound), false, "未知 camera_id");
        return;
    }
    const CameraSpec& spec = plan_.cameras[index];
    if (profile_id != MakeProfileId(spec)) {
        SendError(fd, 400, km3::ToString(ErrorCode::EInvalidRequest), false, "不支持的 profile_id");
        return;
    }
    const CameraStatus status = hub_.Status(static_cast<std::uint32_t>(index));
    if (status.state != CameraState::Available) {
        const bool offline = status.state == CameraState::Offline;
        SendError(fd, 503,
                  km3::ToString(offline ? ErrorCode::EDeviceOffline : ErrorCode::EDeviceError),
                  true, offline ? "相机不在线" : "相机故障");
        return;
    }

    const std::uint64_t now_ms = MonotonicUs() / 1000ULL;
    auto opened = sessions_.Open(now_ms, camera_id, static_cast<std::uint32_t>(index), profile_id);
    if (!opened.ok()) {
        const bool busy = opened.code() == ErrorCode::EDeviceBusy;
        const bool retryable = busy || opened.code() == ErrorCode::EInternal;
        SendError(fd, retryable ? 503 : 400, km3::ToString(opened.code()), retryable,
                  busy ? "并发预算已满" : "会话申请未完成");
        return;
    }
    const std::string session_id = opened.value();

    json response;
    response["device_id"] = device_id_;
    response["camera_id"] = camera_id;
    response["boot_id"] = boot_id_;
    response["session_id"] = session_id;
    response["state"] = "opening";
    response["transport"] = kStreamTransport;
    response["stream_uri"] = StreamUri(request, session_id);
    response["valid_for_ms"] = plan_.session_ttl_ms;
    response["expires_at"] = DeadlineToRfc3339(now_ms, now_ms + plan_.session_ttl_ms);
    response["renews_while_playing"] = true;
    response["effective_profile"] = ProfileJson(spec, profile_id);
    response["error_code"] = "";
    response["retryable"] = false;
    if (!SendText(fd, 200, ReasonText(200), "application/json", response.dump())) {
        sessions_.Release(session_id);
        return;
    }
    std::fprintf(stderr, "km3-video: 已分配会话 camera=%s profile=%s\n",
                 camera_id.c_str(), profile_id.c_str());
}

void VideoServer::ReleaseSession(int fd, const std::string& session_id) {
    // 重复释放按幂等处理：会话已经不在了也算成功。
    sessions_.Release(session_id);
    json response;
    response["device_id"] = device_id_;
    response["session_id"] = session_id;
    response["state"] = "ended";
    response["released"] = true;
    SendText(fd, 200, ReasonText(200), "application/json", response.dump());

}

std::string VideoServer::StreamUri(const Request& request, const std::string& session_id) const {
    std::string host = request.host;
    host = host.substr(0, host.find(':'));
    if (host.empty()) {
        host = plan_.bind_address.empty() ? "127.0.0.1" : plan_.bind_address;
    }
    return "rtsp://" + host + ":" + std::to_string(plan_.rtsp_port) + "/live/" + session_id;
}

}  // namespace km3::video
