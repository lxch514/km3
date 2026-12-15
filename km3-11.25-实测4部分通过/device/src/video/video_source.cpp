/**
 * @file video_source.cpp
 * @brief 单路采集（V4L2 或 UVC 直读）+ RK MPP 硬解/硬编 的 H.264 管线。
 * @hardware UVC 摄像头（MJPG）+ TL3588 VPU（mppjpegdec / mpph264enc）
 * @note 使用采集端时间驱动编码输出时间戳。
 */
#include "km3/video/video_source.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <sstream>
#include <system_error>

#include "km3/clock.hpp"
#include "km3/video/camera_nodes.hpp"

#if defined(KM3_VIDEO_HAVE_GSTREAMER)
#include <gst/app/gstappsink.h>
#include <gst/app/gstappsrc.h>
#include <gst/gst.h>
#endif

#if defined(KM3_VIDEO_HAVE_GSTREAMER) && defined(KM3_VIDEO_HAVE_UVC)
#include <libusb-1.0/libusb.h>
#include <libuvc/libuvc.h>
#include <sys/time.h>
#endif

namespace km3::video {

// UVC 回调向单帧信箱写入最新 JPEG 和采集时间。
struct UvcState {
#if defined(KM3_VIDEO_HAVE_GSTREAMER) && defined(KM3_VIDEO_HAVE_UVC)
    uvc_device_handle_t* handle = nullptr;
#endif
    std::mutex lock;
    std::vector<std::uint8_t> jpeg;
    std::uint64_t seq = 0;
    std::uint64_t capture_us = 0;
    bool has_uvc_capture_time = false;
    std::size_t max_frame_bytes = 0;
    std::string error;   // JPEG 校验错误
    /** 被挡在解码器之前的坏帧：截断（有头无尾）与帧头非法分开计数 */
    std::atomic<std::uint64_t> truncated{0};
    std::atomic<std::uint64_t> bad_header{0};
    /** 通过完整性检查、真正交给编码管线的完整 JPEG 张数 */
    std::atomic<std::uint64_t> complete{0};
    /** 末尾填充字节累计：UVC 传输按微帧对齐，JPEG 后面常带零填充 */
    std::atomic<std::uint64_t> padded_bytes{0};
};

namespace {

constexpr std::uint64_t kOutputTimeoutMs = 4000;   // 无编码输出的看门狗阈值
constexpr std::uint64_t kRebuildBackoffMs = 2000;
constexpr std::uint32_t kStatusIntervalMs = 500;
constexpr std::uint32_t kMaxBackoffSteps = 5;
/** 连续首帧未出到这个次数后就放慢重建间隔，不让一路坏设备把 CPU 与 USB 总线拖住 */
constexpr std::uint32_t kFirstFrameRetryLimit = 5;
constexpr std::uint64_t kFirstFrameBackoffMs = 30000;
/** 计数与阶段汇总的打印间隔 */
constexpr std::uint64_t kCountersIntervalMs = 10000;
/** 停采集时等采集线程退出上限：超过就认定线程卡在驱动里，不再无限 join */
constexpr std::uint64_t kStopWaitMs = 3000;

// 在可中断的间隔内退避。
void Backoff(std::atomic<bool>& running, std::uint64_t total_ms) {
    for (std::uint64_t waited = 0; waited < total_ms && running.load(); waited += 100) {
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
}

#if defined(KM3_VIDEO_HAVE_GSTREAMER) && defined(KM3_VIDEO_HAVE_UVC)

std::once_flag g_uvc_context_once;
uvc_context_t* g_uvc_context = nullptr;
// 串行分配 UVC 设备句柄。
std::mutex g_uvc_open_lock;

// 获取进程共享的 libuvc 上下文。
uvc_context_t* SharedUvcContext() {
    std::call_once(g_uvc_context_once, [] {
        uvc_error_t err = uvc_init(&g_uvc_context, nullptr);
        if (err < 0) {
            g_uvc_context = nullptr;
        }
    });
    return g_uvc_context;
}

struct UvcCandidate {
    uvc_device_t* device = nullptr;
    std::uint32_t bus = 0;
    std::uint32_t address = 0;
    std::uint8_t ports[7] = {};
    int port_count = 0;

    std::string PortChain() const {
        std::string chain;
        for (int i = 0; i < port_count; ++i) {
            if (!chain.empty()) {
                chain += '.';
            }
            chain += std::to_string(ports[i]);
        }
        return chain;
    }
};

// 管理枚举设备引用的生命周期。
struct UvcCandidateList {
    std::vector<UvcCandidate> items;
    ~UvcCandidateList() {
        for (auto& item : items) {
            uvc_unref_device(item.device);
        }
    }
};

// 枚举 UVC 设备及其端口链。
void CollectUvcCandidates(UvcCandidateList& out) {
    uvc_context_t* context = SharedUvcContext();
    if (context == nullptr) {
        return;
    }
    uvc_device_t** list = nullptr;
    if (uvc_get_device_list(context, &list) < 0 || list == nullptr) {
        return;
    }
    for (int i = 0; list[i] != nullptr; ++i) {
        UvcCandidate item;
        item.device = list[i];
        uvc_ref_device(list[i]);   // 自己留一份引用，列表释放后还要能打开
        item.bus = uvc_get_bus_number(list[i]);
        item.address = uvc_get_device_address(list[i]);
        out.items.push_back(item);
    }
    uvc_free_device_list(list, 1);

    libusb_context* usb_context = nullptr;
    if (libusb_init(&usb_context) != 0) {
        return;
    }
    libusb_device** devices = nullptr;
    const ssize_t count = libusb_get_device_list(usb_context, &devices);
    for (ssize_t d = 0; d < count; ++d) {
        for (auto& item : out.items) {
            if (libusb_get_bus_number(devices[d]) != item.bus ||
                libusb_get_device_address(devices[d]) != item.address) {
                continue;
            }
            const int written = libusb_get_port_numbers(
                devices[d], item.ports, static_cast<int>(sizeof(item.ports)));
            if (written > 0) {
                item.port_count = written;
            }
        }
    }
    libusb_free_device_list(devices, 1);
    libusb_exit(usb_context);

    std::sort(out.items.begin(), out.items.end(),
              [](const UvcCandidate& a, const UvcCandidate& b) {
                  if (a.bus != b.bus) {
                      return a.bus < b.bus;
                  }
                  const int common = std::min(a.port_count, b.port_count);
                  for (int i = 0; i < common; ++i) {
                      if (a.ports[i] != b.ports[i]) {
                          return a.ports[i] < b.ports[i];
                      }
                  }
                  return a.port_count < b.port_count;
              });
}

// 完整 JPEG 的长度（不含末尾填充），0 表示这一帧被截断或帧头非法。
//
// 只看封装结构，不解熵编码，因此代价只有一遍线性扫描；目的是把"进解码器之前就已经坏了"的帧
// 挡在 MPP 之外——坏帧送进去只会变成一条硬解失败，六路一起刷屏还看不出是哪一路。
// 与旧 G30 的 jpeg_frame.h 同一套判据：
//   · 必须从 SOI 开始，最后一个段必须是结束了熵编码数据的 EOI（没见到 SOS 就出现的 EOI 不算）；
//   · APP/COM 段里的 FF D9 是数据，不能当图尾；段长必须落在剩余缓冲内；
//   · 熵编码数据里的 FF 00 与 FF D0-D7 是转义与重启标记，不是新段。
std::size_t JpegCompleteSize(const std::uint8_t* data, std::size_t size) {
    if (data == nullptr || size < 4 || data[0] != 0xFF || data[1] != 0xD8) {
        return 0;
    }
    std::size_t pos = 2;
    bool in_scan = false;
    bool saw_scan = false;
    while (pos < size) {
        if (in_scan) {
            while (pos < size && data[pos] != 0xFF) {
                ++pos;
            }
        } else if (data[pos] != 0xFF) {
            return 0;   // 段与段之间只允许 FF 填充，其它字节说明流已经错位
        }
        if (pos >= size) {
            return 0;
        }
        while (pos < size && data[pos] == 0xFF) {
            ++pos;
        }
        if (pos >= size) {
            return 0;
        }
        const std::uint8_t marker = data[pos++];
        if (in_scan && (marker == 0x00 || (marker >= 0xD0 && marker <= 0xD7))) {
            continue;   // 字节填充与重启标记，仍在熵编码数据里
        }
        if (marker == 0xD9) {
            return saw_scan ? pos : 0;
        }
        if (marker == 0x00 || marker == 0xD8 || (marker >= 0xD0 && marker <= 0xD7)) {
            return 0;
        }
        if (marker == 0x01) {
            continue;   // TEM，无长度字段
        }
        if (pos + 2 > size) {
            return 0;
        }
        const std::size_t length = (static_cast<std::size_t>(data[pos]) << 8) | data[pos + 1];
        if (length < 2 || length > size - pos) {
            return 0;
        }
        pos += length;
        in_scan = marker == 0xDA;
        if (in_scan) {
            saw_scan = true;
        }
    }
    return 0;   // 扫到缓冲末尾还没见到 EOI：这一帧被截断
}

// 将 libuvc 的宿主墙钟估计换算成单调时间。
std::uint64_t UvcCaptureTime(const timeval& captured, std::uint64_t arrival_us) {
    timeval wall_now{};
    if (captured.tv_sec <= 0 || captured.tv_usec < 0 || captured.tv_usec >= 1000000 ||
        ::gettimeofday(&wall_now, nullptr) != 0) {
        return 0;
    }
    const auto age_us = (static_cast<std::int64_t>(wall_now.tv_sec) - captured.tv_sec) * 1000000 +
                        wall_now.tv_usec - captured.tv_usec;
    constexpr std::int64_t kMaxUvcEstimateAgeUs = 2000000;
    if (age_us < 0 || age_us > kMaxUvcEstimateAgeUs ||
        static_cast<std::uint64_t>(age_us) >= arrival_us) {
        return 0;
    }
    return arrival_us - static_cast<std::uint64_t>(age_us);
}

// 写入已组装的 JPEG 与宿主侧采集时间。
void OnUvcFrame(uvc_frame_t* frame, void* user) {
    const auto arrival_us = MonotonicUs();
    auto* state = static_cast<UvcState*>(user);
    if (state == nullptr || frame == nullptr || frame->data == nullptr) {
        return;
    }
    if (frame->frame_format != UVC_FRAME_FORMAT_MJPEG || frame->data_bytes < 4 ||
        frame->data_bytes > state->max_frame_bytes) {
        return;
    }
    const auto capture_us = UvcCaptureTime(frame->capture_time, arrival_us);
    const auto* data = static_cast<const std::uint8_t*>(frame->data);
    // 完整性检查放在拿锁之前：扫描要遍历整帧，不该占着信箱锁。
    const std::size_t complete = JpegCompleteSize(data, frame->data_bytes);
    std::lock_guard<std::mutex> guard(state->lock);
    if (complete == 0) {
        // 分两类计数：帧头就不对的（多半是微帧错位/拼帧）与有头无尾的截断。
        // 两者都不进解码器，只在日志里露出数量，现场据此判断是 USB 带宽还是摄像头档位问题。
        if (frame->data_bytes < 2 || data[0] != 0xFF || data[1] != 0xD8) {
            state->bad_header.fetch_add(1, std::memory_order_relaxed);
        } else {
            state->truncated.fetch_add(1, std::memory_order_relaxed);
        }
        return;
    }
    if (complete < frame->data_bytes) {
        // 尾部填充（UVC 按微帧对齐）不算坏帧，但要与"整帧有效"区分开，只做累计。
        state->padded_bytes.fetch_add(frame->data_bytes - complete, std::memory_order_relaxed);
    }
    state->jpeg.assign(data, data + complete);
    state->seq += 1;
    state->complete.fetch_add(1, std::memory_order_relaxed);
    state->capture_us = capture_us == 0 ? arrival_us : capture_us;
    state->has_uvc_capture_time = capture_us != 0;
}

#endif

#if defined(KM3_VIDEO_HAVE_GSTREAMER)

// 扫 Annex-B 起始码，收集 NAL 类型。只关心 VCL(1/5) 与 SPS(7)/PPS(8)。
struct NalInfo {
    bool has_vcl = false;
    bool has_idr = false;
    bool has_sps = false;
    bool has_pps = false;
};

NalInfo ScanNals(const std::uint8_t* data, std::size_t size) {
    NalInfo info;
    for (std::size_t i = 2; i < size; ++i) {
        if (data[i - 2] != 0 || data[i - 1] != 0 || data[i] != 1) {
            continue;
        }
        const std::size_t head = i + 1;
        if (head >= size) {
            break;
        }
        switch (data[head] & 0x1Fu) {
            case 1:
                info.has_vcl = true;
                break;
            case 5:
                info.has_vcl = true;
                info.has_idr = true;
                break;
            case 7:
                info.has_sps = true;
                break;
            case 8:
                info.has_pps = true;
                break;
            default:
                break;
        }
    }
    return info;
}

std::once_flag g_gst_init_once;

// 读取管线时钟与其对应的宿主单调时刻。
bool PipelineTime(GstElement* pipeline, GstClockTime& running_ns, std::uint64_t& mono_us) {
    GstClock* clock = gst_element_get_clock(pipeline);
    if (clock == nullptr) {
        return false;
    }
    const GstClockTime now_ns = gst_clock_get_time(clock);
    mono_us = MonotonicUs();
    gst_object_unref(clock);
    const GstClockTime base_ns = gst_element_get_base_time(pipeline);
    if (!GST_CLOCK_TIME_IS_VALID(now_ns) || !GST_CLOCK_TIME_IS_VALID(base_ns) ||
        now_ns < base_ns) {
        return false;
    }
    running_ns = now_ns - base_ns;
    return true;
}

// 提取 GStreamer 总线错误。
std::string PopBusError(GstElement* pipeline) {
    if (pipeline == nullptr) {
        return std::string();
    }
    GstBus* bus = gst_element_get_bus(pipeline);
    if (bus == nullptr) {
        return std::string();
    }
    std::string detail;
    while (GstMessage* message =
               gst_bus_timed_pop_filtered(bus, 50 * GST_MSECOND, GST_MESSAGE_ERROR)) {
        GError* gst_error = nullptr;
        gchar* debug = nullptr;
        gst_message_parse_error(message, &gst_error, &debug);
        std::string text = gst_error != nullptr ? gst_error->message : std::string();
        if (gst_error != nullptr) {
            g_error_free(gst_error);
        }
        if (debug != nullptr) {
            const std::string raw(debug);
            g_free(debug);
            const std::size_t newline = raw.find_last_of('\n');
            std::string last = newline == std::string::npos ? raw : raw.substr(newline + 1);
            const char* const kPrefix = "system error: ";
            if (last.rfind(kPrefix, 0) == 0) {
                last = last.substr(std::strlen(kPrefix));
            }
            // 从调试消息补全通用错误的原因。
            if (!last.empty() && text.rfind("Internal data stream error", 0) == 0) {
                text += "（" + last + "）";
            }
        }
        if (detail.empty() && !text.empty()) {
            detail = text;
        }
        gst_message_unref(message);
    }
    gst_object_unref(bus);
    return detail;
}

#endif

}  // namespace

CameraSource::CameraSource(std::uint32_t index, CameraSpec spec, StreamHub& hub)
    : index_(index), spec_(std::move(spec)), hub_(hub) {
    if (!spec_.device.empty()) {
        node_ = spec_.device;
    }
}

CameraSource::~CameraSource() {
    if (!Stop()) {
        // 线程还卡在驱动调用里：不能再拆它正在用的成员，交给进程退出带走。
        if (worker_.joinable()) {
            worker_.detach();
        }
    }
}

const char* CameraSource::StageName(SourceStage stage) {
    switch (stage) {
        case SourceStage::Idle:
            return "空闲";
        case SourceStage::PipelineCreated:
            return "创建管线";
        case SourceStage::Playing:
            return "进入 PLAYING";
        case SourceStage::UvcOpened:
            return "打开 UVC";
        case SourceStage::Streaming:
            return "启动采集";
        case SourceStage::FirstJpeg:
            return "收到完整 JPEG";
        case SourceStage::FirstEncoded:
            return "首次编码输出";
        case SourceStage::CaptureStopped:
            return "停止采集";
        case SourceStage::PipelineReleased:
            return "释放管线";
    }
    return "未知";
}

void CameraSource::MarkStage(SourceStage stage) {
    const std::uint64_t now_us = MonotonicUs();
    const std::uint64_t elapsed_ms =
        stage_started_us_ == 0 ? 0 : (now_us - stage_started_us_) / 1000ULL;
    stage_ = stage;
    stage_started_us_ = now_us;
    stage_pub_.store(static_cast<std::uint8_t>(stage), std::memory_order_relaxed);
    stage_started_pub_us_.store(now_us, std::memory_order_relaxed);
    // 阶段、机位、耗时一起打在同一行：六路日志并排看，就知道谁慢、慢在哪一层。
    std::fprintf(stderr, "km3-video: %s 生命周期 阶段=%s 耗时=%llu ms\n", spec_.id.c_str(),
                 StageName(stage), static_cast<unsigned long long>(elapsed_ms));
}

bool CameraSource::StartupStalled(std::uint64_t now_us, std::uint64_t limit_us) const {
    if (stage() >= SourceStage::FirstEncoded) {
        return false;   // 已经出过帧，不再算启动阶段
    }
    const std::uint64_t started_us = stage_started_pub_us_.load(std::memory_order_relaxed);
    return started_us != 0 && now_us > started_us && now_us - started_us >= limit_us;
}

void CameraSource::MarkStageFailure(const char* reason) {
    const std::uint64_t now_us = MonotonicUs();
    const std::uint64_t elapsed_ms =
        stage_started_us_ == 0 ? 0 : (now_us - stage_started_us_) / 1000ULL;
    std::fprintf(stderr, "km3-video: %s 生命周期 阶段=%s 耗时=%llu ms 失败：%s\n",
                 spec_.id.c_str(), StageName(stage_), static_cast<unsigned long long>(elapsed_ms),
                 reason == nullptr ? "未知原因" : reason);
}

bool CameraSource::Start() {
    if (running_.load()) {
        return true;
    }
    // 在编码首帧之前发布离线状态。
    UpdateStatus(false, std::string());
    stage_started_us_ = MonotonicUs();
    stage_started_pub_us_.store(stage_started_us_, std::memory_order_relaxed);
    worker_done_.store(false, std::memory_order_release);
    running_.store(true);
    try {
        worker_ = std::thread([this] { Run(); });
    } catch (const std::system_error& error) {
        // 线程起不来只让这一路失败，不能让异常把整个进程带走——否则六路一起黑屏。
        running_.store(false);
        UpdateStatus(false, std::string("采集线程创建失败：") + error.what());
        return false;
    }
    return true;
}

bool CameraSource::Stop() {
    if (!running_.exchange(false)) {
        return true;
    }
    if (worker_.joinable()) {
        // 有界等待。libuvc 的 uvc_start_streaming 有死在 uvc_stream_stop 里、再也不返回的
        // 先例（内部出错路径上的无超时条件变量）。无限 join 会把整个进程的退出一起拖住，
        // systemd 只能 SIGKILL，反而更容易把摄像头留在脏状态。这里最多等 3 秒。
        const std::uint64_t deadline_us = MonotonicUs() + kStopWaitMs * 1000ULL;
        while (!worker_done_.load(std::memory_order_acquire) && MonotonicUs() < deadline_us) {
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
        if (!worker_done_.load(std::memory_order_acquire)) {
            return false;   // 线程还卡在里面：不 join、不动管线，由上层放弃等待
        }
        worker_.join();
    }
    TeardownPipeline();
    return true;
}

void CameraSource::RefreshCounters() {
    if (uvc_ == nullptr) {
        return;
    }
    jpeg_ok_ = uvc_->complete.load(std::memory_order_relaxed);
    jpeg_bad_ = uvc_->truncated.load(std::memory_order_relaxed) +
                uvc_->bad_header.load(std::memory_order_relaxed);
}

void CameraSource::Run() {
    std::string error;
    // 连续首帧未出时放慢重建：仍会一直重试，但不再每 2 秒占一次 USB 总线与编码器。
    const auto restart_delay_ms = [this]() -> std::uint64_t {
        return first_frame_fails_ >= kFirstFrameRetryLimit ? kFirstFrameBackoffMs
                                                          : kRebuildBackoffMs;
    };
    while (running_.load()) {
        if (pipeline_ == nullptr) {
            if (!BuildPipeline(error)) {
                UpdateStatus(false, error);
                MarkStageFailure(error.c_str());
                build_failures_ = std::min(build_failures_ + 1, kMaxBackoffSteps);
                Backoff(running_, kRebuildBackoffMs * build_failures_);
                continue;
            }
            build_failures_ = 0;
            last_output_ms_ = MonotonicUs() / 1000;
            UpdateStatus(false, std::string());
        }
        bool healthy = true;
        if (spec_.source == SourceKind::Uvc) {
            // 向编码管线提交最新一帧。
            healthy = PushUvcFrame(error);
        }
        if (healthy) {
            healthy = HandleSample(error);
        }
        if (healthy) {
            healthy = CheckBus(error);
        }
        if (!healthy) {
            UpdateStatus(false, error);
            TeardownPipeline();
            ++restarts_;
            Backoff(running_, restart_delay_ms());
            continue;
        }
        const std::uint64_t now_ms = MonotonicUs() / 1000;
        if (now_ms > last_output_ms_ && now_ms - last_output_ms_ > kOutputTimeoutMs) {
            // 还没出过首帧：把"停在哪一层"直接写进日志，六路并排看就知道是 USB、JPEG 还是编码。
            if (stage_ < SourceStage::FirstEncoded) {
                RefreshCounters();
                std::string reason = std::string("首帧未出（4 秒）：停在「") + StageName(stage_) +
                                     "」之前，完整JPEG=" + std::to_string(jpeg_ok_) +
                                     " 坏帧=" + std::to_string(jpeg_bad_) +
                                     " 送入编码=" + std::to_string(submitted_) +
                                     " 编码输出=" + std::to_string(frames_);
                if (first_frame_fails_ < kFirstFrameRetryLimit) {
                    ++first_frame_fails_;
                }
                reason += "，连续第 " + std::to_string(first_frame_fails_) + " 次，重建管线";
                UpdateStatus(false, reason);
            } else {
                first_frame_fails_ = 0;
                UpdateStatus(false, "编码输出中断超过 4 秒，重建管线");
            }
            TeardownPipeline();
            ++restarts_;
            Backoff(running_, restart_delay_ms());
        }
    }
    worker_done_.store(true, std::memory_order_release);
}

bool CameraSource::BuildPipeline(std::string& error) {
#if defined(KM3_VIDEO_HAVE_GSTREAMER)
    // 本轮重建的计时起点：从这一刻到"创建管线"完成，就是搭管线本身的耗时。
    stage_ = SourceStage::PipelineCreated;
    stage_started_us_ = MonotonicUs();
    stage_pub_.store(static_cast<std::uint8_t>(SourceStage::PipelineCreated),
                     std::memory_order_relaxed);
    stage_started_pub_us_.store(stage_started_us_, std::memory_order_relaxed);
    std::call_once(g_gst_init_once, [] { gst_init(nullptr, nullptr); });

    if (spec_.source == SourceKind::V4l2 && !spec_.usb_port_path.empty()) {
        const auto candidates = EnumerateMjpegCameras();
        const auto node = std::find_if(candidates.begin(), candidates.end(), [this](const auto& item) {
            return item.usb_port_path == spec_.usb_port_path;
        });
        if (node == candidates.end()) {
            error = "未发现指定 USB 机位的采集节点";
            return false;
        }
        node_ = node->node;
    }

    const std::uint32_t gop = spec_.gop == 0 ? spec_.fps : spec_.gop;
    const std::uint32_t bps = spec_.bitrate_kbps * 1000;    std::ostringstream pipeline;
    if (spec_.source == SourceKind::TestPattern) {
        pipeline << "videotestsrc is-live=true pattern=ball"
                 << " ! video/x-raw,width=" << spec_.width << ",height=" << spec_.height
                 << ",framerate=" << spec_.fps << "/1"
                 << " ! videoconvert ! video/x-raw,format=NV12";
    } else if (spec_.source == SourceKind::Uvc) {
        // 通过 appsrc 将最新 JPEG 送进编码管线。
        pipeline << "appsrc name=jpeg is-live=true format=time block=false max-buffers=1 leaky-type=downstream"
                 << " caps=\"image/jpeg,width=" << spec_.width << ",height=" << spec_.height
                 << ",framerate=" << spec_.fps << "/1\""
                 << " ! jpegparse ! mppjpegdec format=NV12 ignore-error=true"
                 << " ! video/x-raw,format=NV12";
    } else {
        if (node_.empty()) {
            error = "未解析到摄像头设备节点";
            return false;
        }
        // 使用内存映射方式从 V4L2 读取。
        if (spec_.pixel_format == "YUYV") {
            // 将未压缩 YUYV 转换为编码输入格式。
            pipeline << "v4l2src device=" << node_ << " io-mode=2"
                     << " ! video/x-raw,format=YUY2,width=" << spec_.width
                     << ",height=" << spec_.height << ",framerate=" << spec_.fps << "/1"
                     << " ! videoconvert ! video/x-raw,format=NV12";
        } else {
            pipeline << "v4l2src device=" << node_ << " io-mode=2"
                     << " ! image/jpeg,width=" << spec_.width << ",height=" << spec_.height
                     << ",framerate=" << spec_.fps << "/1"
                     << " ! jpegparse ! mppjpegdec format=NV12 ignore-error=true"
                     << " ! video/x-raw,format=NV12";
        }
    }
    pipeline << " ! queue max-size-buffers=1 max-size-bytes=0 max-size-time=0 leaky=downstream ! mpph264enc bps=" << bps << " bps-min=" << (bps / 10 * 9)
             << " bps-max=" << (bps / 10 * 11) << " rc-mode=cbr gop=" << gop
             << " profile=baseline level=4 header-mode=each-idr max-pending=2 max-reenc=0"
             << " ! h264parse config-interval=-1"
             << " ! video/x-h264,stream-format=byte-stream,alignment=au"
             << " ! appsink name=encoded sync=false async=false max-buffers=2 drop=false";

    GError* gst_error = nullptr;
    pipeline_ = gst_parse_launch(pipeline.str().c_str(), &gst_error);
    if (gst_error != nullptr) {
        error = std::string("管线创建失败: ") + gst_error->message;
        g_clear_error(&gst_error);
        TeardownPipeline();
        return false;
    }
    if (pipeline_ == nullptr) {
        error = "管线创建失败: 空管线";
        return false;
    }
    MarkStage(SourceStage::PipelineCreated);
    sink_ = gst_bin_get_by_name(GST_BIN(pipeline_), "encoded");
    if (sink_ == nullptr) {
        error = "管线缺少 appsink";
        TeardownPipeline();
        return false;
    }
    if (spec_.source == SourceKind::Uvc) {
        appsrc_ = gst_bin_get_by_name(GST_BIN(pipeline_), "jpeg");
        if (appsrc_ == nullptr) {
            error = "管线缺少 appsrc";
            TeardownPipeline();
            return false;
        }
    }
    if (gst_element_set_state(pipeline_, GST_STATE_PLAYING) == GST_STATE_CHANGE_FAILURE) {
        error = "管线进入 PLAYING 失败";
        AppendBusReason(error);
        TeardownPipeline();
        return false;
    }
    if (gst_element_get_state(pipeline_, nullptr, nullptr, 5 * GST_SECOND) ==
        GST_STATE_CHANGE_FAILURE) {
        error = "管线 5 秒内未进入 PLAYING";
        AppendBusReason(error);
        TeardownPipeline();
        return false;
    }
    MarkStage(SourceStage::Playing);
    // 起始相位错开。六路同参数、同启动，关键帧峰值会落在同一时刻：六条 TCP 连接同时往
    // 无线链路灌 IDR，谁都排不出去，最后就是一起断流重连。按机位序号错开 gop/路数 帧
    // （六路 15 帧 → 每路 2 帧、约 66ms），峰值摊到一个 GOP 内，之后各路相位差保持不变。
    // 只影响启动瞬间，最多让最后一路晚约 0.33 秒出图，远小于首帧超时。
    const std::uint32_t lane_count =
        static_cast<std::uint32_t>(std::max<std::size_t>(hub_.cameras(), 1));
    stagger_skip_frames_ = index_ * (gop / lane_count);
    stagger_remaining_ = stagger_skip_frames_;

    // 开启 UVC 直读采集。
    if (spec_.source == SourceKind::Uvc && !OpenUvc(error)) {
        TeardownPipeline();
        return false;
    }
    return true;
#else
    error = "本次构建未启用 GStreamer（KM3_VIDEO_HAVE_GSTREAMER 未定义）";
    return false;
#endif
}

void CameraSource::AppendBusReason(std::string& error) {
#if defined(KM3_VIDEO_HAVE_GSTREAMER)
    const std::string reason = PopBusError(pipeline_);
    if (reason.empty()) {
        return;
    }
    error += "：" + reason;
    // 为缓冲分配失败附加等时带宽排查提示。
    if (reason.find("Failed to allocate required memory") != std::string::npos) {
        error += "（请检查 USB 等时带宽及设备缓冲）";
    }
#endif
}

void CameraSource::TeardownPipeline() {
    // 停止采集并释放编码管线。
    CloseUvc();
    if (stage_ >= SourceStage::Playing && stage_ < SourceStage::CaptureStopped) {
        // V4L2/测试图：停采集就是管线转 NULL，从这一刻起算耗时。
        stage_started_us_ = MonotonicUs();
        MarkStage(SourceStage::CaptureStopped);
    }
#if defined(KM3_VIDEO_HAVE_GSTREAMER)
    if (pipeline_ != nullptr) {
        gst_element_set_state(pipeline_, GST_STATE_NULL);
    }
    if (appsrc_ != nullptr) {
        gst_object_unref(appsrc_);
        appsrc_ = nullptr;
    }
    if (sink_ != nullptr) {
        gst_object_unref(sink_);
        sink_ = nullptr;
    }
    if (pipeline_ != nullptr) {
        gst_object_unref(pipeline_);
        pipeline_ = nullptr;
    }
#else
    pipeline_ = nullptr;
    sink_ = nullptr;
#endif
    if (stage_ >= SourceStage::PipelineCreated && stage_ < SourceStage::PipelineReleased) {
        MarkStage(SourceStage::PipelineReleased);
    }
    // 这一轮管线彻底结束，下一次重建重新从"创建管线"计时。
    stage_ = SourceStage::Idle;
    stage_started_us_ = 0;
    stage_pub_.store(static_cast<std::uint8_t>(SourceStage::Idle), std::memory_order_relaxed);
    stage_started_pub_us_.store(0, std::memory_order_relaxed);
    uvc_seq_ = 0;
    last_capture_us_ = 0;
    capture_timing_logged_ = false;
    hub_.ResetCamera(index_);
}

bool CameraSource::OpenUvc(std::string& error) {
#if defined(KM3_VIDEO_HAVE_GSTREAMER) && defined(KM3_VIDEO_HAVE_UVC)
    uvc_ = std::make_unique<UvcState>();
    uvc_->max_frame_bytes = 2U * static_cast<std::size_t>(spec_.width) * spec_.height;
    // 按物理机位打开 UVC 设备。
    //
    // libuvc 的上下文与设备枚举是进程共享的，这一段必须串行；但只把"枚举 + 打开 + 协商档位"
    // 放进来，起流放到锁外——一路设备卡住时其余五路不该跟着等这把锁。等锁超过 500 ms 也打一行，
    // 把这种互相等待直接暴露出来，而不是让六路一起安静地慢。
    uvc_stream_ctrl_t ctrl = {};
    uvc_device_handle_t* handle = nullptr;
    const std::uint64_t lock_start_us = MonotonicUs();
    {
        std::lock_guard<std::mutex> guard(g_uvc_open_lock);
        const std::uint64_t waited_ms = (MonotonicUs() - lock_start_us) / 1000ULL;
        if (waited_ms >= 500) {
            std::fprintf(stderr, "km3-video: %s 打开 UVC 等待其他路释放句柄 %llu ms\n",
                         spec_.id.c_str(), static_cast<unsigned long long>(waited_ms));
        }
        if (SharedUvcContext() == nullptr) {
            error = "libuvc 初始化失败";
            return false;
        }
        UvcCandidateList candidates;
        CollectUvcCandidates(candidates);
        auto selected = candidates.items.end();
        if (!spec_.usb_port_path.empty()) {
            selected = std::find_if(candidates.items.begin(), candidates.items.end(), [this](const auto& item) {
                return UsbPortPath(item.bus, item.PortChain()) == spec_.usb_port_path;
            });
        } else if (spec_.index < candidates.items.size()) {
            selected = candidates.items.begin() + spec_.index;
            spec_.usb_port_path = UsbPortPath(selected->bus, selected->PortChain());
            if (spec_.usb_port_path.empty()) {
                error = "无法核对 UVC 物理机位";
                return false;
            }
        }
        if (selected == candidates.items.end()) {
            error = "未发现指定 UVC 机位";
            return false;
        }
        const UvcCandidate& picked = *selected;
        uvc_error_t result = uvc_open(picked.device, &handle);
        if (result < 0) {
            error = std::string("打开 UVC 设备失败：") + uvc_strerror(result);
            return false;
        }
        result = uvc_get_stream_ctrl_format_size(handle, &ctrl, UVC_FRAME_FORMAT_MJPEG,
                                                 static_cast<int>(spec_.width),
                                                 static_cast<int>(spec_.height),
                                                 static_cast<int>(spec_.fps));
        if (result < 0) {
            error = std::string("摄像头不支持该 MJPG 档位：") + uvc_strerror(result);
            uvc_close(handle);
            return false;
        }
        const std::uint32_t fps = spec_.fps == 0 ? 30 : spec_.fps;
        if (ctrl.dwFrameInterval != 10000000u / fps) {
            error = "摄像头没有按请求帧率协商";
            uvc_close(handle);
            return false;
        }
        node_ = UsbPortPath(picked.bus, picked.PortChain());
    }
    MarkStage(SourceStage::UvcOpened);
    uvc_->handle = handle;
    // 应用配置的等时传输上限。
    ctrl.dwMaxPayloadTransferSize = spec_.uvc_payload;
    const uvc_error_t started = uvc_start_streaming(handle, &ctrl, &OnUvcFrame, uvc_.get(), 0);
    if (started < 0) {
        error = std::string("启动 UVC 采集失败：") + uvc_strerror(started);
        CloseUvc();
        return false;
    }
    MarkStage(SourceStage::Streaming);
    return true;
#else
    error = "本次构建未启用 UVC 直读（KM3_VIDEO_HAVE_UVC 未定义）";
    return false;
#endif
}

void CameraSource::CloseUvc() {
#if defined(KM3_VIDEO_HAVE_GSTREAMER) && defined(KM3_VIDEO_HAVE_UVC)
    if (uvc_ != nullptr && uvc_->handle != nullptr) {
        // 从现在开始计时，下面的阶段耗时就是停采集本身的开销，不含之前出图的那段时间。
        stage_started_us_ = MonotonicUs();
        uvc_stop_streaming(uvc_->handle);
        uvc_close(uvc_->handle);
        uvc_->handle = nullptr;
        if (stage_ >= SourceStage::Streaming && stage_ < SourceStage::CaptureStopped) {
            MarkStage(SourceStage::CaptureStopped);
        }
    }
#endif
    uvc_.reset();
}

bool CameraSource::PushUvcFrame(std::string& error) {
#if defined(KM3_VIDEO_HAVE_GSTREAMER) && defined(KM3_VIDEO_HAVE_UVC)
    if (uvc_ == nullptr || appsrc_ == nullptr) {
        return true;
    }
    // 完整 JPEG 由回调线程直接统计：这里一看到计数非零就记阶段，误差最多一帧。
    if (stage_ < SourceStage::FirstJpeg &&
        uvc_->complete.load(std::memory_order_relaxed) != 0) {
        MarkStage(SourceStage::FirstJpeg);
    }
    // 坏帧统计：被挡在解码器之前的有多少、其中截断与坏头各多少。
    // 只在真的出现过才打（10 秒一行），正常运行时日志里不会多出东西。
    const std::uint64_t stat_ms = MonotonicUs() / 1000ULL;
    if (stat_ms >= next_jpeg_stat_ms_) {
        next_jpeg_stat_ms_ = stat_ms + 10000ULL;
        const auto truncated = uvc_->truncated.load(std::memory_order_relaxed);
        const auto bad_header = uvc_->bad_header.load(std::memory_order_relaxed);
        const auto padded = uvc_->padded_bytes.load(std::memory_order_relaxed);
        if (truncated != 0 || bad_header != 0) {
            std::fprintf(stderr,
                         "km3-video: %s 丢弃坏帧 截断=%llu 坏帧头=%llu（未进解码器），"
                         "尾部填充累计=%llu KB\n",
                         spec_.id.c_str(), static_cast<unsigned long long>(truncated),
                         static_cast<unsigned long long>(bad_header),
                         static_cast<unsigned long long>(padded / 1024ULL));
        }
    }
    GstBuffer* buffer = nullptr;
    std::uint64_t capture_us = 0;
    bool has_uvc_capture_time = false;
    {
        std::lock_guard<std::mutex> guard(uvc_->lock);
        if (!uvc_->error.empty()) {
            error = uvc_->error;
            uvc_->error.clear();
            return false;
        }
        if (uvc_->seq == uvc_seq_ || uvc_->jpeg.empty()) {
            return true;   // 没有新帧，让出 CPU 给编码线程
        }
        // 起始相位错开：这几帧认下来但不送管线，让本路的关键帧晚一点出现。
        if (stagger_remaining_ > 0) {
            --stagger_remaining_;
            uvc_seq_ = uvc_->seq;
            return true;
        }
        buffer = gst_buffer_new_allocate(nullptr, uvc_->jpeg.size(), nullptr);
        if (buffer != nullptr) {
            gst_buffer_fill(buffer, 0, uvc_->jpeg.data(), uvc_->jpeg.size());
        }
        uvc_seq_ = uvc_->seq;
        capture_us = uvc_->capture_us;
        has_uvc_capture_time = uvc_->has_uvc_capture_time;
    }
    if (buffer == nullptr) {
        error = "分配 JPEG 缓冲失败";
        return false;
    }
    std::uint64_t now_us = 0;
    GstClockTime pipeline_ns = 0;
    if (!PipelineTime(pipeline_, pipeline_ns, now_us) || capture_us == 0 || capture_us > now_us ||
        now_us - capture_us > pipeline_ns / GST_USECOND) {
        gst_buffer_unref(buffer);
        return true;
    }
    GST_BUFFER_PTS(buffer) = pipeline_ns - (now_us - capture_us) * GST_USECOND;
    GST_BUFFER_DTS(buffer) = GST_BUFFER_PTS(buffer);
    GST_BUFFER_DURATION(buffer) = GST_SECOND / spec_.fps;
    if (!capture_timing_logged_) {
        capture_timing_logged_ = true;
        std::fprintf(stderr, "km3-video: %s 首帧采集时钟：%s\n", spec_.id.c_str(),
                     has_uvc_capture_time ? "libuvc 宿主时间估计" : "UVC 完整帧回调单调时间");
    }
    const GstFlowReturn pushed = gst_app_src_push_buffer(GST_APP_SRC(appsrc_), buffer);
    if (pushed != GST_FLOW_OK && pushed != GST_FLOW_FLUSHING) {
        error = "JPEG 帧送入管线失败";
        return false;
    }
    ++submitted_;
    return true;
#else
    (void)error;
    return true;
#endif
}

bool CameraSource::HandleSample(std::string& error) {
#if defined(KM3_VIDEO_HAVE_GSTREAMER)
    if (sink_ == nullptr) {
        return true;
    }
    // 按采集方式设置取帧等待时间。
    const GstClockTime timeout =
        spec_.source == SourceKind::Uvc ? 5 * GST_MSECOND : 200 * GST_MSECOND;
    GstSample* sample = gst_app_sink_try_pull_sample(GST_APP_SINK(sink_), timeout);
    if (sample == nullptr) {
        return true;   // 超时不算错误，由看门狗和 bus 判定
    }
    GstBuffer* buffer = gst_sample_get_buffer(sample);
    GstMapInfo map = {};
    if (buffer != nullptr && gst_buffer_map(buffer, &map, GST_MAP_READ)) {
        const NalInfo nal = ScanNals(map.data, map.size);
        if (nal.has_vcl) {
            if (nal.has_idr && !(nal.has_sps && nal.has_pps)) {
                error = "关键帧缺少 SPS/PPS";
                gst_buffer_unmap(buffer, &map);
                gst_sample_unref(sample);
                return false;
            }
            GstClockTime running_ns = 0;
            std::uint64_t output_us = 0;
            const GstSegment* segment = gst_sample_get_segment(sample);
            const GstClockTime pts_ns = GST_BUFFER_PTS(buffer);
            const GstClockTime sample_ns = segment == nullptr || !GST_CLOCK_TIME_IS_VALID(pts_ns)
                ? GST_CLOCK_TIME_NONE
                : gst_segment_to_running_time(segment, GST_FORMAT_TIME, pts_ns);
            if (!GST_CLOCK_TIME_IS_VALID(sample_ns) ||
                !PipelineTime(pipeline_, running_ns, output_us) || sample_ns > running_ns ||
                (running_ns - sample_ns) / GST_USECOND >= output_us) {
                error = "编码输出缺少有效的采集时间";
                gst_buffer_unmap(buffer, &map);
                gst_sample_unref(sample);
                return false;
            }
            const auto capture_us = output_us - (running_ns - sample_ns) / GST_USECOND;
            if (capture_us <= last_capture_us_) {
                error = "编码输出的采集时间倒退";
                gst_buffer_unmap(buffer, &map);
                gst_sample_unref(sample);
                return false;
            }
            if (last_capture_us_ == 0) {
                if (stage_ < SourceStage::FirstEncoded) {
                    MarkStage(SourceStage::FirstEncoded);
                }
                // 出过首帧就说明这一轮管线是好的，首帧失败的退避重新起算。
                first_frame_fails_ = 0;
                std::fprintf(stderr, "km3-video: %s 首个编码访问单元采集至输出 %llu 微秒\n",
                             spec_.id.c_str(),
                             static_cast<unsigned long long>(output_us - capture_us));
            }
            last_capture_us_ = capture_us;
            frames_ += 1;
            bytes_ += map.size;
            last_output_ms_ = output_us / 1000;
            if (nal.has_idr) {
                // 关键帧观测：六路是不是同一时刻出峰值，看这几行的时间戳就够。
                // 时刻取自同一条单调时钟，各路可直接横比。
                if (last_idr_ms_ != 0) {
                    idr_interval_ms_ = static_cast<std::int64_t>(last_output_ms_ - last_idr_ms_);
                }
                last_idr_ms_ = last_output_ms_;
                last_idr_size_ = map.size;
                ++idr_count_;
                if (last_output_ms_ >= next_idr_stat_ms_) {
                    next_idr_stat_ms_ = last_output_ms_ + 5000ULL;
                    std::fprintf(stderr,
                                 "km3-video: %s 关键帧 第 %llu 张 大小=%zu KB 间隔=%lld ms "
                                 "时刻=%llu ms\n",
                                 spec_.id.c_str(), static_cast<unsigned long long>(idr_count_),
                                 map.size / 1024U,
                                 static_cast<long long>(idr_interval_ms_),
                                 static_cast<unsigned long long>(last_output_ms_));
                }
            }
            hub_.Publish(index_, nal.has_idr, capture_us, map.data, map.size);
            RefreshStatus(last_output_ms_, true, std::string());
        }
        gst_buffer_unmap(buffer, &map);
    }
    gst_sample_unref(sample);
    return true;
#else
    (void)error;
    return false;
#endif
}

bool CameraSource::CheckBus(std::string& error) {
#if defined(KM3_VIDEO_HAVE_GSTREAMER)
    if (pipeline_ == nullptr) {
        return true;
    }
    GstBus* bus = gst_element_get_bus(pipeline_);
    if (bus == nullptr) {
        return true;
    }
    bool healthy = true;
    GstMessage* message = gst_bus_timed_pop_filtered(
        bus, 0, static_cast<GstMessageType>(GST_MESSAGE_ERROR | GST_MESSAGE_EOS));
    if (message != nullptr) {
        if (GST_MESSAGE_TYPE(message) == GST_MESSAGE_ERROR) {
            GError* gst_error = nullptr;
            gchar* debug = nullptr;
            gst_message_parse_error(message, &gst_error, &debug);
            error = gst_error != nullptr ? gst_error->message : "管线错误";
            g_clear_error(&gst_error);
            g_free(debug);
        } else {
            error = "管线结束（EOS）";
        }
        gst_message_unref(message);
        healthy = false;
    }
    gst_object_unref(bus);
    return healthy;
#else
    (void)error;
    return false;
#endif
}

void CameraSource::RefreshStatus(std::uint64_t now_ms, bool online, const std::string& error) {
    window_.emplace_back(now_ms, bytes_);
    while (window_.size() > 2 && window_.front().first + 3000 < now_ms) {
        window_.erase(window_.begin());
    }
    // 每 10 秒一行：四个计数并排看，就知道这一路走到哪一层、哪个计数不再增长。
    if (now_ms >= next_counters_ms_) {
        next_counters_ms_ = now_ms + kCountersIntervalMs;
        RefreshCounters();
        if (uvc_ != nullptr) {
            std::fprintf(stderr,
                         "km3-video: %s 计数 完整JPEG=%llu 坏帧=%llu 送入编码=%llu 编码输出=%llu "
                         "阶段=%s\n",
                         spec_.id.c_str(), static_cast<unsigned long long>(jpeg_ok_),
                         static_cast<unsigned long long>(jpeg_bad_),
                         static_cast<unsigned long long>(submitted_),
                         static_cast<unsigned long long>(frames_), StageName(stage_));
        } else {
            std::fprintf(stderr, "km3-video: %s 计数 编码输出=%llu 阶段=%s\n", spec_.id.c_str(),
                         static_cast<unsigned long long>(frames_), StageName(stage_));
        }
    }
    if (now_ms > last_status_ms_ && now_ms - last_status_ms_ < kStatusIntervalMs) {
        return;
    }
    last_status_ms_ = now_ms;
    UpdateStatus(online, error);
}

void CameraSource::UpdateStatus(bool online, const std::string& error) {
    CameraStatus status;
    status.state = !error.empty() ? CameraState::Fault
                                  : (online ? CameraState::Available : CameraState::Offline);
    status.source_online = online;
    status.encoding = online;
    status.width = spec_.width;
    status.height = spec_.height;
    status.fps = spec_.fps;
    status.frames = frames_;
    status.bytes = bytes_;
    status.restarts = restarts_;
    status.last_output_ms = last_output_ms_;
    status.node = node_;
    status.error = error;
    // 记录本轮采集异常的具体原因，带上所在阶段。
    if (!error.empty() && error != last_logged_error_) {
        last_logged_error_ = error;
        std::fprintf(stderr, "km3-video: 第 %u 路（%s）采集异常：%s（阶段=%s）\n",
                     static_cast<unsigned>(index_),
                     node_.empty() ? "测试图源" : node_.c_str(), error.c_str(),
                     StageName(stage_));
    } else if (online && error.empty()) {
        last_logged_error_.clear();
    }
    if (window_.size() >= 2) {
        const auto& first = window_.front();
        const auto& last = window_.back();
        const std::uint64_t elapsed_ms = last.first > first.first ? last.first - first.first : 0;
        if (elapsed_ms > 0) {
            status.encoded_mbps = static_cast<double>(last.second - first.second) * 8.0 /
                                  static_cast<double>(elapsed_ms) / 1000.0;
        }
    }
    hub_.SetStatus(index_, status);
}

}  // namespace km3::video
