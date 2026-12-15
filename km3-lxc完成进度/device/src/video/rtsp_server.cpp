/**
 * @file rtsp_server.cpp
 * @brief RTSP 推流端实现：RFC 2326 的 OPTIONS/DESCRIBE/SETUP/PLAY/TEARDOWN，
 *        H.264 按 RFC 6184 打包成 RTP，经 RTSP 连接的 TCP 交织通道发送。
 * @hardware RK3588 板端网口/无线链路
 * @note 会话凭据单连接占用，交织包独立计算写入时限。
 */
#include "km3/video/rtsp_server.hpp"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "km3/clock.hpp"
#include "km3/error_code.hpp"
#include "video_socket.hpp"

namespace km3::video {

namespace {

constexpr std::size_t kMaxRequestBytes = 8192;
constexpr std::size_t kRtpHeaderBytes = 12;
constexpr std::size_t kMaxRtpPayload = 1400;   // 单个 RTP 包载荷上限
constexpr int kRtpPayloadType = 96;
constexpr std::uint64_t kRtpClockHz = 90000;
constexpr int kPollSliceMs = 20;
constexpr int kIdlePollMs = 50;
constexpr std::uint64_t kHandshakeTimeoutMs = 5000;
constexpr std::uint64_t kControlSendTimeoutUs = 1000000;
/** 连续这么久一帧都发不出去，说明链路已经排不空，主动断开恢复；不再往堵死的缓冲里塞数据 */
constexpr std::uint64_t kBacklogStallMs = 4000;
/** 排空速率采样的最小间隔：太短的间隔里字节数变化会被时钟抖动淹没 */
constexpr std::uint64_t kOutqSampleMinUs = 20000;
/** 队列这么久都没往下走，说明之前的排空速率已经不作数了 */
constexpr std::uint64_t kOutqStaleMs = 500;

std::string ToLower(std::string text) {
    for (char& ch : text) {
        if (ch >= 'A' && ch <= 'Z') {
            ch = static_cast<char>(ch - 'A' + 'a');
        }
    }
    return text;
}

std::string Trim(const std::string& text) {
    const auto begin = text.find_first_not_of(" \t");
    if (begin == std::string::npos) {
        return std::string();
    }
    const auto end = text.find_last_not_of(" \t\r");
    return text.substr(begin, end - begin + 1);
}

std::string Base64(const std::uint8_t* data, std::size_t size) {
    static const char* kTable = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    out.reserve((size + 2) / 3 * 4);
    std::size_t index = 0;
    while (index + 2 < size) {
        const std::uint32_t block = (static_cast<std::uint32_t>(data[index]) << 16) |
                                    (static_cast<std::uint32_t>(data[index + 1]) << 8) |
                                    static_cast<std::uint32_t>(data[index + 2]);
        out.push_back(kTable[(block >> 18) & 0x3F]);
        out.push_back(kTable[(block >> 12) & 0x3F]);
        out.push_back(kTable[(block >> 6) & 0x3F]);
        out.push_back(kTable[block & 0x3F]);
        index += 3;
    }
    const std::size_t left = size - index;
    if (left == 1) {
        const std::uint32_t block = static_cast<std::uint32_t>(data[index]) << 16;
        out.push_back(kTable[(block >> 18) & 0x3F]);
        out.push_back(kTable[(block >> 12) & 0x3F]);
        out.append("==");
    } else if (left == 2) {
        const std::uint32_t block = (static_cast<std::uint32_t>(data[index]) << 16) |
                                    (static_cast<std::uint32_t>(data[index + 1]) << 8);
        out.push_back(kTable[(block >> 18) & 0x3F]);
        out.push_back(kTable[(block >> 12) & 0x3F]);
        out.push_back(kTable[(block >> 6) & 0x3F]);
        out.push_back('=');
    }
    return out;
}

// Annex-B 起始码切分，输出指向原缓冲的 NAL 视图（不含起始码）。
struct NalView {
    const std::uint8_t* data = nullptr;
    std::size_t size = 0;
};

void SplitAnnexB(const std::uint8_t* data, std::size_t size, std::vector<NalView>& out) {
    out.clear();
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
        if (inside) {
            NalView nal;
            nal.data = data + start;
            nal.size = index - start;
            if (nal.size > 0) {
                out.push_back(nal);
            }
        }
        index += four ? 4 : 3;
        start = index;
        inside = true;
    }
    if (inside && start < size) {
        NalView nal;
        nal.data = data + start;
        nal.size = size - start;
        if (nal.size > 0) {
            out.push_back(nal);
        }
    }
}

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
        case 454:
            return "Session Not Found";
        case 461:
            return "Unsupported Transport";
        case 503:
            return "Service Unavailable";
        default:
            return "Error";
    }
}

}  // namespace

struct RtspServer::Connection {
    int fd = -1;
    std::string inbox;

    std::string session_id;
    std::uint32_t camera_index = 0;
    int rtp_channel = 0;
    int rtcp_channel = 1;
    std::uint16_t sequence = 0;
    std::uint32_t ssrc = 0;

    std::shared_ptr<FrameQueue> queue;
    bool claimed = false;
    bool playing = false;
    bool send_failed = false;
    const char* close_reason = "服务停止";
    std::uint64_t last_frame_ms = 0;
    std::uint64_t rtp_origin_us = 0;
    std::uint64_t accepted_ms = 0;
    std::uint64_t sent_frames = 0;
    /** 写前积压判断：两次 SIOCOUTQ 采样算出链路排空速率，丢帧数与时长为界 */
    std::uint64_t outq_bytes = 0;
    std::uint64_t outq_us = 0;
    std::uint64_t outq_drop_ms = 0;   // 队列上次变少的时刻
    std::uint64_t drain_bps = 0;   // 排空速率（字节/秒），取两次采样之间队列减少量
    bool drain_valid = false;
    std::uint64_t backlog_drops = 0;
    std::uint64_t backlog_since_ms = 0;   // 连续丢帧的起始时刻
    std::uint64_t backlog_log_ms = 0;
    /** 发送尾延迟：最近一帧写完用了多久、峰值多少。只用于观测与调参，不拿来推算链路吞吐 */
    std::uint64_t tail_us_last = 0;
    std::uint64_t tail_us_max = 0;

    std::thread worker;
    std::atomic<bool> done{false};
};

RtspServer::RtspServer(const VideoPlan& plan, StreamHub& hub, SessionRegistry& sessions)
    : plan_(plan), hub_(hub), sessions_(sessions) {}

RtspServer::~RtspServer() {
    Stop();
}

bool RtspServer::Start(std::string& error) {
    if (running_.load()) {
        return true;
    }
    if (plan_.rtsp_port == 0) {
        error = "未配置 video.stream.rtsp_port，RTSP 推流不启动";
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
    address.sin_port = htons(plan_.rtsp_port);
    if (plan_.bind_address.empty() ||
        ::inet_pton(AF_INET, plan_.bind_address.c_str(), &address.sin_addr) != 1) {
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
    port_ = plan_.rtsp_port;
    running_.store(true);
    accept_thread_ = std::thread([this] { AcceptLoop(); });
    std::fprintf(stderr, "km3-video: RTSP 推流监听 %s:%u（RTP/AVP/TCP）\n",
                 plan_.bind_address.empty() ? "0.0.0.0" : plan_.bind_address.c_str(),
                 static_cast<unsigned>(port_));
    return true;
}

void RtspServer::Stop() {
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

void RtspServer::StopAllConnections() {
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

void RtspServer::AcceptLoop() {
    while (running_.load()) {
        pollfd descriptor = {};
        descriptor.fd = listen_fd_;
        descriptor.events = POLLIN;
        const int ready = ::poll(&descriptor, 1, 200);
        ReapFinished();
        if (ready <= 0) {
            continue;
        }
        const int fd = ::accept(listen_fd_, nullptr, nullptr);
        if (fd < 0) {
            continue;
        }
        const int nodelay = 1;
        const int send_buffer = static_cast<int>(plan_.rtsp_send_buffer_bytes);
        if (::setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &nodelay, sizeof(nodelay)) != 0 ||
            ::setsockopt(fd, SOL_SOCKET, SO_SNDBUF, &send_buffer, sizeof(send_buffer)) != 0) {
            ::close(fd);
            continue;
        }

        auto connection = std::make_unique<Connection>();
        connection->fd = fd;
        connection->accepted_ms = MonotonicUs() / 1000ULL;
        connection->sequence = static_cast<std::uint16_t>(connection->accepted_ms & 0xFFFF);
        connection->ssrc = 0x4B4D3300u ^ static_cast<std::uint32_t>(connection->accepted_ms);
        Connection* handle = connection.get();
        {
            std::lock_guard<std::mutex> lock(connections_mutex_);
            if (active_fds_.size() >= plan_.max_total_sessions + 8U) {
                ::close(fd);
                continue;
            }
            active_fds_.push_back(fd);
            connections_.push_back(std::move(connection));
        }
        handle->worker = std::thread([this, handle] {
            RunConnection(*handle);
            {
                std::lock_guard<std::mutex> lock(connections_mutex_);
                for (auto it = active_fds_.begin(); it != active_fds_.end(); ++it) {
                    if (*it == handle->fd) {
                        active_fds_.erase(it);
                        break;
                    }
                }
                ::close(handle->fd);
            }
            handle->done.store(true);
        });
    }
}

void RtspServer::ReapFinished() {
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

int RtspServer::FillSocket(Connection& connection, int timeout_ms) {
    pollfd descriptor = {};
    descriptor.fd = connection.fd;
    descriptor.events = POLLIN;
    const int ready = ::poll(&descriptor, 1, timeout_ms);
    if (ready <= 0) {
        if (ready < 0 && errno != EINTR) {
            connection.close_reason = "套接字轮询失败";
            return -1;
        }
        return 0;
    }
    if ((descriptor.revents & (POLLERR | POLLNVAL)) != 0) {
        connection.close_reason = "对端连接异常";
        return -1;
    }
    if ((descriptor.revents & POLLHUP) != 0) {
        connection.close_reason = "对端关闭";
        return -1;
    }
    char chunk[1024];
    const ssize_t size = ::recv(connection.fd, chunk, sizeof(chunk), MSG_DONTWAIT);
    if (size < 0 && (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK)) {
        return 0;
    }
    if (size <= 0) {
        connection.close_reason = size == 0 ? "对端关闭" : "读取套接字失败";
        return -1;
    }
    connection.inbox.append(chunk, static_cast<std::size_t>(size));
    if (connection.inbox.size() > kMaxRequestBytes) {
        connection.close_reason = "请求超限";
        return -1;
    }
    return 1;
}

bool RtspServer::TakeRequest(Connection& connection, Request& request) {
    // 同一连接可能收到客户端的 RTCP 交织包。
    while (!connection.inbox.empty() && connection.inbox.front() == '$') {
        if (connection.inbox.size() < 4) {
            return false;
        }
        const auto* bytes = reinterpret_cast<const unsigned char*>(connection.inbox.data());
        const auto length = 4U + (static_cast<unsigned>(bytes[2]) << 8U) + bytes[3];
        if (length > kMaxRequestBytes) {
            connection.send_failed = true;
            return false;
        }
        if (connection.inbox.size() < length) {
            return false;
        }
        connection.inbox.erase(0, length);
    }
    const auto header_end = connection.inbox.find("\r\n\r\n");
    if (header_end == std::string::npos) {
        return false;
    }
    const std::string block = connection.inbox.substr(0, header_end);
    std::size_t consumed = header_end + 4;

    std::size_t content_length = 0;
    std::vector<std::string> lines;
    std::size_t begin = 0;
    while (begin <= block.size()) {
        const auto end = block.find("\r\n", begin);
        if (end == std::string::npos) {
            lines.push_back(block.substr(begin));
            break;
        }
        lines.push_back(block.substr(begin, end - begin));
        begin = end + 2;
    }
    if (lines.empty()) {
        connection.inbox.erase(0, consumed);
        return false;
    }

    const std::string& first = lines[0];
    const auto first_space = first.find(' ');
    const auto second_space = first_space == std::string::npos ? std::string::npos
                                                               : first.find(' ', first_space + 1);
    if (first_space == std::string::npos || second_space == std::string::npos) {
        connection.inbox.erase(0, consumed);
        return false;
    }
    request.method = first.substr(0, first_space);
    request.uri = first.substr(first_space + 1, second_space - first_space - 1);
    request.cseq.clear();
    request.headers.clear();
    for (std::size_t i = 1; i < lines.size(); ++i) {
        const auto colon = lines[i].find(':');
        if (colon == std::string::npos) {
            continue;
        }
        const std::string name = ToLower(Trim(lines[i].substr(0, colon)));
        const std::string value = Trim(lines[i].substr(colon + 1));
        if (name == "cseq") {
            request.cseq = value;
        } else if (name == "content-length") {
            content_length = static_cast<std::size_t>(std::strtoul(value.c_str(), nullptr, 10));
        }
        request.headers.emplace_back(name, value);
    }
    if (content_length > kMaxRequestBytes - consumed) {
        connection.send_failed = true;
        return false;
    }
    if (connection.inbox.size() < consumed + content_length) {
        return false;
    }
    connection.inbox.erase(0, consumed + content_length);
    return true;
}

std::string RtspServer::HeaderOf(const Request& request, const std::string& name) const {
    const std::string key = ToLower(name);
    for (const auto& header : request.headers) {
        if (header.first == key) {
            return header.second;
        }
    }
    return std::string();
}

std::string RtspServer::SessionIdOfUri(const std::string& uri) const {
    std::string rest = uri;
    const auto scheme = rest.find("://");
    if (scheme != std::string::npos) {
        rest = rest.substr(scheme + 3);
        const auto slash = rest.find('/');
        rest = slash == std::string::npos ? std::string() : rest.substr(slash);
    }
    const auto query = rest.find('?');
    if (query != std::string::npos) {
        rest.resize(query);
    }
    // 期望 /live/<session_id>[/trackID=0]
    const auto first = rest.find('/');
    if (first == std::string::npos) {
        return std::string();
    }
    const auto second = rest.find('/', first + 1);
    if (second == std::string::npos) {
        return std::string();
    }
    const std::string kind = rest.substr(first + 1, second - first - 1);
    if (kind != "live") {
        return std::string();
    }
    const auto third = rest.find('/', second + 1);
    return third == std::string::npos ? rest.substr(second + 1)
                                      : rest.substr(second + 1, third - second - 1);
}

bool RtspServer::SendResponse(
    Connection& connection, const std::string& cseq, int status, const std::string& reason,
    const std::vector<std::pair<std::string, std::string>>& headers, const std::string& body) {
    std::string text = "RTSP/1.0 " + std::to_string(status) + " " + reason + "\r\n";
    if (!cseq.empty()) {
        text += "CSeq: " + cseq + "\r\n";
    }
    for (const auto& header : headers) {
        text += header.first + ": " + header.second + "\r\n";
    }
    if (!body.empty()) {
        text += "Content-Length: " + std::to_string(body.size()) + "\r\n";
        text += "Content-Type: application/sdp\r\n";
    }
    text += "\r\n";
    text += body;
    connection.send_failed = !WriteSocketUntil(connection.fd, text.data(), text.size(),
                                               MonotonicUs() + kControlSendTimeoutUs);
    return !connection.send_failed;
}

RtspServer::PacketSend RtspServer::SendInterleaved(
    Connection& connection, int channel, const std::uint8_t* data, std::size_t size,
    std::uint64_t deadline_us) {
    std::uint8_t record[4 + kRtpHeaderBytes + kMaxRtpPayload];
    record[0] = '$';
    record[1] = static_cast<std::uint8_t>(channel & 0xFF);
    record[2] = static_cast<std::uint8_t>((size >> 8) & 0xFF);
    record[3] = static_cast<std::uint8_t>(size & 0xFF);
    std::memcpy(record + 4, data, size);
    const auto result = WriteSocketRecord(connection.fd, record, 4 + size, deadline_us);
    if (result.outcome == SocketIo::Ready) {
        return PacketSend::Sent;
    }
    // 一个字节都没写进去：这一包还对端可见为零，可以整帧放弃、等下一张 IDR。
    if (result.outcome == SocketIo::Deadline && result.accepted == 0) {
        return PacketSend::DropFrame;
    }
    // 已经写进去一部分：剩余字节不能跳过——接收端会把这包后面的数据当成它的载荷，
    // 流从此错位。只能关掉连接重来，这也是"写前判断"要放在动手之前的原因。
    connection.close_reason = result.outcome == SocketIo::Deadline ? "交织包部分发送超时"
                                                                  : "媒体发送失败";
    return PacketSend::Close;
}

bool RtspServer::BuildSdp(std::uint32_t camera_index, const std::string& session_id,
                          std::string& sdp) const {
    std::vector<std::uint8_t> sps;
    std::vector<std::uint8_t> pps;
    if (!hub_.ParameterSets(camera_index, sps, pps) || sps.size() < 4 || pps.empty()) {
        return false;
    }
    char profile_level[16] = {};
    std::snprintf(profile_level, sizeof(profile_level), "%02X%02X%02X", sps[1], sps[2], sps[3]);

    const std::string camera_id =
        camera_index < plan_.cameras.size() ? plan_.cameras[camera_index].id : "camera";
    sdp = "v=0\r\n";
    sdp += "o=- 0 0 IN IP4 0.0.0.0\r\n";
    sdp += "s=KM3 " + camera_id + "\r\n";
    sdp += "c=IN IP4 0.0.0.0\r\n";
    sdp += "t=0 0\r\n";
    sdp += "a=control:*\r\n";
    sdp += "a=range:npt=0-\r\n";
    sdp += "m=video 0 RTP/AVP " + std::to_string(kRtpPayloadType) + "\r\n";
    sdp += "a=rtpmap:" + std::to_string(kRtpPayloadType) + " H264/" +
           std::to_string(kRtpClockHz) + "\r\n";
    sdp += "a=fmtp:" + std::to_string(kRtpPayloadType) +
           " packetization-mode=1;profile-level-id=" + profile_level +
           ";sprop-parameter-sets=" + Base64(sps.data(), sps.size()) + "," +
           Base64(pps.data(), pps.size()) + "\r\n";
    // 媒体 control 给绝对路径：客户端按"目录 + 末段替换"拼 URL 时不会把会话号吃掉。
    sdp += "a=control:/live/" + session_id + "/trackID=0\r\n";
    return true;
}

void RtspServer::HandleRequest(Connection& connection, const Request& request, bool& keep_alive) {
    const std::string& method = request.method;
    if (method == "OPTIONS") {
        SendResponse(connection, request.cseq, 200, ReasonText(200),
                     {{"Public", "OPTIONS, DESCRIBE, SETUP, PLAY, TEARDOWN, GET_PARAMETER"}}, "");
        return;
    }
    if (method == "DESCRIBE") {
        keep_alive = HandleDescribe(connection, request);
        return;
    }
    if (method == "SETUP") {
        keep_alive = HandleSetup(connection, request);
        return;
    }
    if (method == "PLAY") {
        keep_alive = HandlePlay(connection, request);
        return;
    }
    if (method == "TEARDOWN") {
        HandleTeardown(connection, request);
        keep_alive = false;
        return;
    }
    if (method == "GET_PARAMETER" || method == "SET_PARAMETER") {
        SendResponse(connection, request.cseq, 200, ReasonText(200), {}, "");
        return;
    }
    SendResponse(connection, request.cseq, 405, ReasonText(405), {}, "");
}

bool RtspServer::HandleDescribe(Connection& connection, const Request& request) {
    const std::string session_id = SessionIdOfUri(request.uri);
    const std::uint64_t now_ms = MonotonicUs() / 1000ULL;
    auto found = sessions_.Find(session_id, now_ms);
    if (!found.ok() || (connection.claimed && session_id != connection.session_id)) {
        SendResponse(connection, request.cseq, 404, ReasonText(404), {}, "");
        return true;
    }
    connection.session_id = session_id;
    connection.camera_index = found.value().camera_index;

    std::string sdp;
    if (!BuildSdp(connection.camera_index, session_id, sdp)) {
        // 参数集还没出来：明确让客户端稍后重试，不拿空 SDP 糊过去。
        SendResponse(connection, request.cseq, 503, ReasonText(503), {{"Retry-After", "1"}}, "");
        return true;
    }
    SendResponse(connection, request.cseq, 200, ReasonText(200), {}, sdp);
    return true;
}

bool RtspServer::HandleSetup(Connection& connection, const Request& request) {
    // 有的客户端会把 URL 拼成 /live/trackID=0（末段替换），此时只能靠本连接已绑定的会话。
    std::string session_id = SessionIdOfUri(request.uri);
    if (session_id.empty()) {
        session_id = connection.session_id;
    }
    const std::uint64_t now_ms = MonotonicUs() / 1000ULL;
    auto found = sessions_.Find(session_id, now_ms);
    if (!found.ok() || (connection.claimed && session_id != connection.session_id)) {
        SendResponse(connection, request.cseq, 454, ReasonText(454), {}, "");
        return true;
    }
    const std::string transport = HeaderOf(request, "Transport");
    if (transport.find("RTP/AVP/TCP") == std::string::npos) {
        // 本端只提供 TCP 交织；UDP 明确拒绝，别让客户端以为降级成功。
        SendResponse(connection, request.cseq, 461, ReasonText(461), {}, "");
        return true;
    }
    const auto interleaved = transport.find("interleaved=");
    if (interleaved != std::string::npos) {
        int first = 0;
        int second = 1;
        if (std::sscanf(transport.c_str() + interleaved + 12, "%d-%d", &first, &second) == 2) {
            if (first < 0 || first > 255 || second < 0 || second > 255) {
                SendResponse(connection, request.cseq, 400, ReasonText(400), {}, "");
                return true;
            }
            connection.rtp_channel = first;
            connection.rtcp_channel = second;
        }
    }
    if (!connection.claimed && !sessions_.Claim(session_id, now_ms)) {
        SendResponse(connection, request.cseq, 454, ReasonText(454), {}, "");
        return true;
    }
    connection.claimed = true;
    connection.session_id = session_id;
    connection.camera_index = found.value().camera_index;

    char reply[128] = {};
    std::snprintf(reply, sizeof(reply), "RTP/AVP/TCP;unicast;interleaved=%d-%d;ssrc=%08X",
                  connection.rtp_channel, connection.rtcp_channel, connection.ssrc);
    SendResponse(connection, request.cseq, 200, ReasonText(200),
                 {{"Transport", reply},
                  {"Session", session_id + ";timeout=" + std::to_string(plan_.session_ttl_ms / 1000)}},
                 "");
    return true;
}

bool RtspServer::HandlePlay(Connection& connection, const Request& request) {
    if (!connection.claimed) {
        SendResponse(connection, request.cseq, 454, ReasonText(454), {}, "");
        return true;
    }
    const std::string header = HeaderOf(request, "Session");
    if (!header.empty() && header != connection.session_id) {
        SendResponse(connection, request.cseq, 454, ReasonText(454), {}, "");
        return true;
    }
    const std::uint64_t now_ms = MonotonicUs() / 1000ULL;
    auto found = sessions_.Find(connection.session_id, now_ms);
    if (!found.ok()) {
        SendResponse(connection, request.cseq, 454, ReasonText(454), {}, "");
        return true;
    }
    const CameraStatus status = hub_.Status(connection.camera_index);
    if (status.state != CameraState::Available) {
        SendResponse(connection, request.cseq, 503, ReasonText(503), {}, "");
        return true;
    }
    if (!connection.queue) {
        connection.queue = hub_.Subscribe(connection.camera_index);
    }
    if (!connection.queue) {
        SendResponse(connection, request.cseq, 503, ReasonText(503), {}, "");
        return false;
    }
    connection.playing = true;
    connection.last_frame_ms = now_ms;

    std::string uri = request.uri;
    if (uri.find("/trackID=") == std::string::npos) {
        uri += "/trackID=0";
    }
    const std::string info = "url=" + uri + ";seq=" + std::to_string(connection.sequence) +
                             ";rtptime=0";
    SendResponse(connection, request.cseq, 200, ReasonText(200),
                 {{"Session", connection.session_id}, {"RTP-Info", info}, {"Range", "npt=0.000-"}},
                 "");
    return true;
}

void RtspServer::HandleTeardown(Connection& connection, const Request& request) {
    SendResponse(connection, request.cseq, 200, ReasonText(200),
                 {{"Session", connection.session_id}}, "");
    connection.playing = false;
    connection.close_reason = "对端结束会话";
}

bool RtspServer::PumpFrames(Connection& connection) {
    if (!connection.queue) {
        return false;
    }
    EncodedFrame frame;
    const auto still_recent = [this, &connection](std::uint64_t now_ms) {
        if (now_ms - connection.last_frame_ms <= plan_.first_frame_timeout_ms) {
            return true;
        }
        connection.close_reason = "有效帧中断超时";
        return false;
    };
    if (!connection.queue->Pop(frame, std::chrono::milliseconds(kPollSliceMs))) {
        return still_recent(MonotonicUs() / 1000ULL);
    }
    const auto now_us = MonotonicUs();
    const auto age_limit_us = static_cast<std::uint64_t>(plan_.frame_max_age_ms) * 1000U;
    if (frame.capture_us == 0 || frame.capture_us > now_us ||
        now_us - frame.capture_us >= age_limit_us) {
        connection.queue->Reset();
        return still_recent(now_us / 1000ULL);
    }
    const auto write_limit_us = static_cast<std::uint64_t>(plan_.rtsp_send_timeout_ms) * 1000U;
    const auto deadline_us = std::min(now_us + write_limit_us, frame.capture_us + age_limit_us);
    if (connection.rtp_origin_us == 0) {
        connection.rtp_origin_us = frame.capture_us;
    }
    if (frame.capture_us < connection.rtp_origin_us) {
        connection.close_reason = "采集时间回退";
        return false;
    }
    const auto capture_elapsed = frame.capture_us - connection.rtp_origin_us;
    const auto timestamp = static_cast<std::uint32_t>(capture_elapsed * 9U / 100U);
    std::vector<NalView> nals;
    SplitAnnexB(frame.data.data(), frame.data.size(), nals);
    if (nals.empty()) {
        return true;
    }

    const auto camera_label = [this](std::uint32_t index) {
        return index < plan_.cameras.size() ? plan_.cameras[index].id : std::string("camera");
    };

    // 写之前先看发送积压。
    //
    // 交织包的四个字节头一写下去，这一包就必须写完：写到一半放弃，接收端会把后面的数据
    // 当成这个包剩下的载荷，只能断开连接（APP 那边就是一次黑屏重连）。所以判断必须放在
    // 还没动笔的时候——余量不足就整帧不发，清掉本路旧访问单元、等下一张带 SPS/PPS 的 IDR，
    // 连接照旧用下去。这与旧 G30"慢端清队列、按路等关键帧"是同一个做法，区别只是 KM3 走
    // TCP，开写之前还得保证这一包一定写得完。
    //
    // 判据只用 SIOCOUTQ 两次采样的差值：队列在这段时间里少了多少字节，就是链路真的排空了
    // 多少字节。上次 socket 写入耗时不能当吞吐——内核缓冲还空着时几十 KB 写进去也是立刻
    // 返回，缓冲一满又立刻卡住，这个数字跟无线链路排空快慢没有对应关系。
    const std::size_t au_bytes =
        frame.data.size() + 4U * (frame.data.size() / kMaxRtpPayload + 1U);
    const long pending_sample = PendingBytes(connection.fd);
    if (pending_sample >= 0) {
        const std::size_t queued = static_cast<std::size_t>(pending_sample);
        const std::uint64_t sample_ms = now_us / 1000ULL;
        if (connection.outq_us != 0 && now_us > connection.outq_us &&
            queued < connection.outq_bytes) {
            const std::uint64_t dt_us = now_us - connection.outq_us;
            connection.outq_drop_ms = sample_ms;
            if (dt_us >= kOutqSampleMinUs) {
                const std::uint64_t rate =
                    (connection.outq_bytes - queued) * 1000000ULL / dt_us;
                connection.drain_bps = connection.drain_valid
                                           ? (connection.drain_bps * 3ULL + rate) / 4ULL
                                           : rate;
                connection.drain_valid = true;
            }
        }
        // 队列排空、或者一直没往下走：之前的排空速率已经过期。宁可退回保守判据，
        // 也不能拿一个旧数字放行——那正是"看着挺快、写下去却卡死"的来源。
        if (queued == 0 || (connection.outq_drop_ms != 0 &&
                            sample_ms - connection.outq_drop_ms > kOutqStaleMs)) {
            connection.drain_valid = false;
            connection.drain_bps = 0;
        }
        connection.outq_bytes = queued;
        connection.outq_us = now_us;

        const std::size_t send_buffer = plan_.rtsp_send_buffer_bytes < 16384U
                                            ? std::size_t{16384}
                                            : static_cast<std::size_t>(plan_.rtsp_send_buffer_bytes);
        const std::uint64_t left_us = deadline_us > now_us ? deadline_us - now_us : 0U;
        const std::size_t need = queued + au_bytes;
        std::uint64_t wait_us = 0;
        bool tight = false;
        if (connection.drain_valid && connection.drain_bps != 0) {
            // 内核缓冲能直接吃下的字节不用等链路，只有超出缓冲的那部分才要排队排空。
            const std::uint64_t overflow = need > send_buffer ? need - send_buffer : 0U;
            wait_us = overflow * 1000000ULL / connection.drain_bps;
            // 排空预计超过剩余时限的八成就不开写：开了也写不完，只会换来一次断开重连。
            tight = wait_us > left_us * 4ULL / 5ULL;
        } else {
            // 还没有排空样本（刚连上、或队列刚排空）：只在缓冲已堆到四分之三、本帧又有分量
            // 时保守丢弃。拿不准就先写，真写不完由"部分写超时断开"兜底。
            tight = queued * 4U >= send_buffer * 3U && au_bytes * 8U > send_buffer;
        }
        if (tight) {
            ++connection.backlog_drops;
            const std::uint64_t now_ms = now_us / 1000ULL;
            if (connection.backlog_since_ms == 0) {
                connection.backlog_since_ms = now_ms;
            }
            connection.queue->Reset();   // 清掉本路旧访问单元，等下一张 IDR
            if (now_ms - connection.backlog_log_ms >= 1000ULL) {
                connection.backlog_log_ms = now_ms;
                std::fprintf(
                    stderr,
                    "km3-video: %s 发送积压，丢掉本帧等下一张 IDR（已排队 %zu KB，本帧 %zu KB，"
                    "排空速率 %llu KB/s，排空预计 %llu ms，剩余 %llu ms，累计丢 %llu）\n",
                    camera_label(connection.camera_index).c_str(), queued / 1024U,
                    au_bytes / 1024U,
                    static_cast<unsigned long long>(connection.drain_bps / 1024ULL),
                    static_cast<unsigned long long>(wait_us / 1000ULL),
                    static_cast<unsigned long long>(left_us / 1000ULL),
                    static_cast<unsigned long long>(connection.backlog_drops));
            }
            // 一直排不出去就不再空转：丢满这段时间就断开，让对端重连后重新协商，
            // 不再把新数据塞进已经堵死的缓冲里。
            if (now_ms - connection.backlog_since_ms >= kBacklogStallMs) {
                connection.close_reason = "发送积压持续，链路排空不足，主动断开恢复";
                return false;
            }
            return still_recent(now_ms);
        }
        connection.backlog_since_ms = 0;
    }

    const auto recover_frame = [&](PacketSend sent) {
        if (sent != PacketSend::DropFrame) {
            return false;
        }
        // 序号留缺口后丢弃当前访问单元，队列等待本路下一张关键帧。
        connection.queue->Reset();
        return still_recent(MonotonicUs() / 1000ULL);
    };
    // 整帧计时起点：写完只把这个耗时记成发送尾延迟，不用它推算链路吞吐。
    const std::uint64_t write_start_us = MonotonicUs();
    // 按交织包计算写入时限
    const auto packet_deadline = [&]() { return MonotonicUs() + write_limit_us; };
    std::vector<std::uint8_t> packet(kRtpHeaderBytes + kMaxRtpPayload);
    for (std::size_t nal_index = 0; nal_index < nals.size(); ++nal_index) {
        const NalView& nal = nals[nal_index];
        const bool last_nal = nal_index + 1 == nals.size();
        if (nal.size + kRtpHeaderBytes <= kMaxRtpPayload) {
            // 单 NAL 包
            packet[0] = 0x80;
            packet[1] = static_cast<std::uint8_t>(kRtpPayloadType | (last_nal ? 0x80 : 0x00));
            packet[2] = static_cast<std::uint8_t>(connection.sequence >> 8);
            packet[3] = static_cast<std::uint8_t>(connection.sequence & 0xFF);
            packet[4] = static_cast<std::uint8_t>(timestamp >> 24);
            packet[5] = static_cast<std::uint8_t>(timestamp >> 16);
            packet[6] = static_cast<std::uint8_t>(timestamp >> 8);
            packet[7] = static_cast<std::uint8_t>(timestamp & 0xFF);
            packet[8] = static_cast<std::uint8_t>(connection.ssrc >> 24);
            packet[9] = static_cast<std::uint8_t>(connection.ssrc >> 16);
            packet[10] = static_cast<std::uint8_t>(connection.ssrc >> 8);
            packet[11] = static_cast<std::uint8_t>(connection.ssrc & 0xFF);
            std::memcpy(packet.data() + kRtpHeaderBytes, nal.data, nal.size);
            const std::size_t total = kRtpHeaderBytes + nal.size;
            const auto sent =
                SendInterleaved(connection, connection.rtp_channel, packet.data(), total,
                                packet_deadline());
            ++connection.sequence;
            if (sent != PacketSend::Sent) {
                return recover_frame(sent);
            }
            continue;
        }

        // FU-A 分片
        const std::uint8_t indicator =
            static_cast<std::uint8_t>((nal.data[0] & 0xE0) | 28);   // 保留 NRI、类型置 28
        const std::uint8_t type = static_cast<std::uint8_t>(nal.data[0] & 0x1F);
        std::size_t offset = 1;
        while (offset < nal.size) {
            const std::size_t chunk =
                std::min(kMaxRtpPayload - 2, nal.size - offset);
            const bool start = offset == 1;
            const bool end = offset + chunk >= nal.size;
            packet[0] = 0x80;
            packet[1] = static_cast<std::uint8_t>(
                kRtpPayloadType | ((end && last_nal) ? 0x80 : 0x00));
            packet[2] = static_cast<std::uint8_t>(connection.sequence >> 8);
            packet[3] = static_cast<std::uint8_t>(connection.sequence & 0xFF);
            packet[4] = static_cast<std::uint8_t>(timestamp >> 24);
            packet[5] = static_cast<std::uint8_t>(timestamp >> 16);
            packet[6] = static_cast<std::uint8_t>(timestamp >> 8);
            packet[7] = static_cast<std::uint8_t>(timestamp & 0xFF);
            packet[8] = static_cast<std::uint8_t>(connection.ssrc >> 24);
            packet[9] = static_cast<std::uint8_t>(connection.ssrc >> 16);
            packet[10] = static_cast<std::uint8_t>(connection.ssrc >> 8);
            packet[11] = static_cast<std::uint8_t>(connection.ssrc & 0xFF);
            packet[12] = indicator;
            packet[13] = static_cast<std::uint8_t>((start ? 0x80 : 0x00) | (end ? 0x40 : 0x00) | type);
            std::memcpy(packet.data() + kRtpHeaderBytes + 2, nal.data + offset, chunk);
            const std::size_t total = kRtpHeaderBytes + 2 + chunk;
            const auto sent =
                SendInterleaved(connection, connection.rtp_channel, packet.data(), total,
                                packet_deadline());
            ++connection.sequence;
            if (sent != PacketSend::Sent) {
                return recover_frame(sent);
            }
            offset += chunk;
        }
    }

    // 写完一帧后重取采样基线：下一次写前采样与这一刻之间没有本连接的写入，
    // 两次 SIOCOUTQ 之差才是链路真实排空的字节数。原来拿"写之前"的深度当基线，
    // 会把本帧自己写进去的字节从排空量里减掉，把链路能力低估到实际值的几分之一。
    const long after_pending = PendingBytes(connection.fd);
    if (after_pending >= 0) {
        connection.outq_bytes = static_cast<std::size_t>(after_pending);
        connection.outq_us = MonotonicUs();
    }

    // 整帧写完：只记录发送尾延迟（把这一帧写进内核缓冲用了多久），不当链路吞吐用。
    connection.tail_us_last = MonotonicUs() - write_start_us;
    if (connection.tail_us_last > connection.tail_us_max) {
        connection.tail_us_max = connection.tail_us_last;
    }
    ++connection.sent_frames;
    connection.backlog_since_ms = 0;
    const std::uint64_t after_ms = MonotonicUs() / 1000ULL;
    connection.last_frame_ms = after_ms;
    if ((connection.sent_frames == 1 && !sessions_.MarkPlaying(connection.session_id, after_ms)) ||
        !sessions_.Touch(connection.session_id, after_ms, connection.sent_frames)) {
        connection.close_reason = "会话到期或已释放";
        return false;
    }
    return true;
}

void RtspServer::RunConnection(Connection& connection) {
    bool keep_alive = true;
    while (keep_alive && running_.load()) {
        const auto now_ms = MonotonicUs() / 1000ULL;
        if (!connection.playing && now_ms - connection.accepted_ms >= kHandshakeTimeoutMs) {
            connection.close_reason = "握手超时";
            break;
        }
        if (connection.claimed &&
            !sessions_.Touch(connection.session_id, now_ms, connection.sent_frames)) {
            connection.close_reason = "会话到期或已释放";
            break;
        }
        const int filled = FillSocket(connection, connection.playing ? 0 : kIdlePollMs);
        if (filled < 0) {
            break;
        }
        if (filled > 0) {
            Request request;
            while (TakeRequest(connection, request)) {
                HandleRequest(connection, request, keep_alive);
                if (!keep_alive) {
                    break;
                }
            }
        }
        if (connection.send_failed) {
            connection.close_reason = "控制报文读写失败";
            break;
        }
        if (!keep_alive) {
            break;
        }
        if (connection.playing && !PumpFrames(connection)) {
            break;
        }
    }

    if (connection.queue) {
        connection.queue->Close();
        hub_.Unsubscribe(connection.queue);
        connection.queue.reset();
    }
    if (connection.claimed) {
        sessions_.Release(connection.session_id);
    }
    if (connection.claimed) {
        std::fprintf(stderr,
                     "km3-video: RTSP 相机 %u 连接结束（%s；发送 %llu 帧，积压丢 %llu 帧，"
                     "发送尾延迟 最近 %llu ms、峰值 %llu ms）\n",
                     connection.camera_index, connection.close_reason,
                     static_cast<unsigned long long>(connection.sent_frames),
                     static_cast<unsigned long long>(connection.backlog_drops),
                     static_cast<unsigned long long>(connection.tail_us_last / 1000ULL),
                     static_cast<unsigned long long>(connection.tail_us_max / 1000ULL));
    }
}

}  // namespace km3::video
