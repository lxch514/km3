/**
 * @file test_video.cpp
 * @brief T03 视频模块的单元测试：配置、稳定编号、帧队列、会话状态机。
 * @hardware 无（纯逻辑，可在板端或主机上跑）
 * @note 断言集中在"错了会很难查"的地方：错误状态不得变成 playing、
 *       慢观看端不得跨越参考链发 P 帧、重复释放不得报错、过期后不得续期。
 */
#include <sys/socket.h>
#include <unistd.h>

#include <cstdint>
#include <string>
#include <vector>

#include "km3/video/camera_nodes.hpp"
#include "km3/video/video_hub.hpp"
#include "km3/video/video_plan.hpp"
#include "km3/video/video_session.hpp"
#include "km3/video/video_types.hpp"
#include "km3/clock.hpp"
#include "../src/video/video_socket.hpp"
#include "test_harness.hpp"

using namespace km3::video;
using km3::ErrorCode;

namespace {

std::string PlanJson(const std::string& camera_override, const std::string& stream = "") {
    const std::string stream_json = stream.empty() ? std::string() : R"("stream": {)" + stream + "},";
    return R"({"video": {)" + stream_json + R"("cameras": [)" + camera_override + R"(]}})";
}

std::string CameraJson(const std::string& id, const std::string& body = "") {
    return R"({"id":")" + id + R"(","label":"测试","resolution":"1280x720","fps":30,
             "bitrate_kbps":2000)" + (body.empty() ? "" : "," + body) + "}";
}

const char* kProfile = "1280x720p30_h264";

EncodedFrame MakeFrame(std::uint32_t camera, bool key, std::uint8_t tag) {
    EncodedFrame frame;
    frame.camera = camera;
    frame.key = key;
    frame.capture_us = 1000;
    frame.data.assign(4, tag);
    return frame;
}

}  // namespace

KM3_TEST(plan_parses_six_cameras) {
    std::string cameras;
    for (int i = 0; i < 6; ++i) {
        if (i > 0) {
            cameras += ",";
        }
        cameras += CameraJson("cam" + std::to_string(i));
    }
    auto plan = LoadVideoPlanText(
        PlanJson(cameras, R"("listen_port": 8096, "max_total_sessions": 6)"));
    KM3_REQUIRE(plan.ok());
    KM3_CHECK_EQ(plan.value().cameras.size(), static_cast<std::size_t>(6));
    KM3_CHECK_EQ(plan.value().cameras[0].width, 1280u);
    KM3_CHECK_EQ(plan.value().cameras[0].height, 720u);
    KM3_CHECK_EQ(plan.value().cameras[0].label, std::string("测试"));
    KM3_CHECK_EQ(plan.value().cameras[0].pixel_format, std::string("MJPG"));
    KM3_CHECK_EQ(plan.value().stream_port, static_cast<std::uint16_t>(8096));
    KM3_CHECK_EQ(plan.value().max_total_sessions, 6u);
    KM3_CHECK_EQ(plan.value().cameras[3].index, 3u);   // 未写 index 时按声明顺序
}

KM3_TEST(plan_defaults_do_not_listen) {
    // 没配 stream 段就不监听任何端口，单模块只跑采集。
    auto plan = LoadVideoPlanText(PlanJson(CameraJson("cam0")));
    KM3_REQUIRE(plan.ok());
    KM3_CHECK_EQ(plan.value().stream_port, static_cast<std::uint16_t>(0));
    KM3_CHECK_EQ(plan.value().max_sessions_per_camera, 1u);
}

KM3_TEST(plan_rejects_missing_resolution) {
    const std::string camera = R"({"id":"cam0","fps":30,"bitrate_kbps":2000})";
    auto plan = LoadVideoPlanText(PlanJson(camera));
    KM3_CHECK(!plan.ok());
    KM3_CHECK(plan.code() == ErrorCode::EInvalidConfig);
}

KM3_TEST(plan_rejects_duplicate_id) {
    const std::string cameras = CameraJson("cam0") + "," + CameraJson("cam0");
    auto plan = LoadVideoPlanText(PlanJson(cameras));
    KM3_CHECK(!plan.ok());
}

KM3_TEST(plan_rejects_non_mjpeg_v4l2) {
    auto plan = LoadVideoPlanText(
        PlanJson(CameraJson("cam0", R"("pixel_format":"YUYV")")));
    // YUYV 1080p30 单路就超出 USB2.0 实测带宽，多路必须走 MJPEG。
    KM3_CHECK(!plan.ok());
}

KM3_TEST(plan_rejects_unknown_source_kind) {
    auto plan = LoadVideoPlanText(PlanJson(CameraJson("cam0", R"("source":"rtsp")")));
    KM3_CHECK(!plan.ok());
}

KM3_TEST(plan_accepts_test_pattern) {
    auto plan = LoadVideoPlanText(PlanJson(CameraJson("cam0", R"("source":"test")")));
    KM3_REQUIRE(plan.ok());
    KM3_CHECK(plan.value().cameras[0].source == SourceKind::TestPattern);
}

KM3_TEST(plan_rejects_privileged_port) {
    auto plan = LoadVideoPlanText(
        PlanJson(CameraJson("cam0"), R"("listen_port": 80, "max_total_sessions": 1)"));
    KM3_CHECK(!plan.ok());
}

KM3_TEST(plan_rejects_zero_sessions_when_listening) {
    auto plan = LoadVideoPlanText(
        PlanJson(CameraJson("cam0"), R"("listen_port": 8096, "max_total_sessions": 0)"));
    // 开会话服务就必须显式给并发预算，不猜"大概一路"。
    KM3_CHECK(!plan.ok());
}

KM3_TEST(plan_empty_cameras_is_valid) {
    auto plan = LoadVideoPlanText(R"({"video": {"cameras": []}})");
    KM3_REQUIRE(plan.ok());
    KM3_CHECK_EQ(plan.value().cameras.size(), static_cast<std::size_t>(0));
}

KM3_TEST(plan_parses_rtsp_port) {
    auto plan = LoadVideoPlanText(PlanJson(
        CameraJson("cam0", R"("source":"test")"),
        R"("rtsp_port": 8554, "listen_port": 8096, "max_total_sessions": 1)"));
    KM3_REQUIRE(plan.ok());
    KM3_CHECK_EQ(plan.value().rtsp_port, static_cast<std::uint16_t>(8554));
    KM3_CHECK_EQ(plan.value().stream_port, static_cast<std::uint16_t>(8096));
}

KM3_TEST(plan_rejects_privileged_rtsp_port) {
    // RTSP 端口和会话端点一样受特权端口限制，端口写错必须在启动前拒绝。
    auto plan = LoadVideoPlanText(
        PlanJson(CameraJson("cam0", R"("source":"test")"), R"("rtsp_port": 554)"));
    KM3_CHECK(!plan.ok());
}

KM3_TEST(plan_without_rtsp_port_does_not_publish) {
    auto plan = LoadVideoPlanText(PlanJson(CameraJson("cam0", R"("source":"test")")));
    KM3_REQUIRE(plan.ok());
    KM3_CHECK_EQ(plan.value().rtsp_port, static_cast<std::uint16_t>(0));
}

KM3_TEST(usb_order_is_numeric_per_segment) {
    // 字符串比较会把 "1.10" 排到 "1.9" 前面，插口一多编号就乱。
    KM3_CHECK(UsbCameraOrderLess(1, "1.9", 1, "1.10"));
    KM3_CHECK(UsbCameraOrderLess(1, "1.2.3", 1, "1.2.4"));
    KM3_CHECK(UsbCameraOrderLess(1, "1.2", 2, "1.1"));
    KM3_CHECK(UsbCameraOrderLess(1, "1.2", 1, "1.2.1"));
    KM3_CHECK(!UsbCameraOrderLess(2, "1.1", 1, "9.9"));
}

KM3_TEST(profile_id_reflects_effective_parameters) {
    CameraSpec spec;
    spec.width = 1920;
    spec.height = 1080;
    spec.fps = 30;
    KM3_CHECK_EQ(MakeProfileId(spec), std::string("1920x1080p30_h264"));
}

KM3_TEST(queue_waits_for_key_frame) {
    FrameQueue queue(0, 8, 8192, 2000);
    KM3_CHECK(!queue.Push(MakeFrame(0, false, 1), 1500));   // 先来的 P 帧必须丢
    KM3_CHECK(queue.Push(MakeFrame(0, true, 2), 1500));
    KM3_CHECK(queue.Push(MakeFrame(0, false, 3), 1500));    // 关键帧之后才允许 P 帧
    EncodedFrame out;
    KM3_REQUIRE(queue.Pop(out, std::chrono::milliseconds(10)));
    KM3_CHECK(out.key);
    KM3_CHECK_EQ(queue.resyncs(), static_cast<std::uint64_t>(0));
}

KM3_TEST(queue_overflow_clears_and_rewaits_key) {
    FrameQueue queue(0, 2, 8192, 2000);
    KM3_CHECK(queue.Push(MakeFrame(0, true, 1), 1500));
    KM3_CHECK(queue.Push(MakeFrame(0, true, 2), 1500));
    // 溢出后丢弃依赖旧参考帧的画面，收到新 IDR 后恢复。
    KM3_CHECK(!queue.Push(MakeFrame(0, false, 3), 1500));
    KM3_CHECK_EQ(queue.resyncs(), static_cast<std::uint64_t>(1));
    KM3_CHECK_EQ(queue.size(), static_cast<std::size_t>(0));
    KM3_CHECK(!queue.Push(MakeFrame(0, false, 4), 1500));
    KM3_CHECK(queue.Push(MakeFrame(0, true, 5), 1500));
    KM3_CHECK(queue.Push(MakeFrame(0, false, 6), 1500));
}

KM3_TEST(queue_byte_and_age_limits_recover_at_idr) {
    FrameQueue queue(0, 8, 6, 250);
    KM3_CHECK(queue.Push(MakeFrame(0, true, 1), 1000));
    KM3_CHECK(!queue.Push(MakeFrame(0, false, 2), 1000));
    KM3_CHECK_EQ(queue.size(), 0u);
    KM3_CHECK(queue.Push(MakeFrame(0, true, 3), 1100));
    KM3_CHECK(!queue.Push(MakeFrame(0, true, 4), 1250));
    KM3_CHECK_EQ(queue.size(), 0u);
    auto newer = MakeFrame(0, true, 5);
    newer.capture_us = 1300;
    KM3_CHECK(queue.Push(newer, 1300));
    KM3_CHECK_EQ(queue.resyncs(), 2u);
}

KM3_TEST(queue_reset_drops_pending_and_counts_resync) {
    FrameQueue queue(0, 8, 8192, 2000);
    KM3_CHECK(queue.Push(MakeFrame(0, true, 1), 1500));
    queue.Reset();
    KM3_CHECK_EQ(queue.size(), static_cast<std::size_t>(0));
    KM3_CHECK_EQ(queue.resyncs(), static_cast<std::uint64_t>(1));
    KM3_CHECK(!queue.Push(MakeFrame(0, false, 2), 1500));
}

KM3_TEST(queue_pop_times_out_without_frames) {
    FrameQueue queue(0, 8, 8192, 2000);
    EncodedFrame out;
    KM3_CHECK(!queue.Pop(out, std::chrono::milliseconds(5)));
}

KM3_TEST(session_admission_and_busy) {
    SessionRegistry registry(1, 1, 60000);
    auto first = registry.Open(0, "cam0", 0, kProfile);
    KM3_REQUIRE(first.ok());
    KM3_CHECK_EQ(first.value().size(), static_cast<std::size_t>(32));
    auto second = registry.Open(10, "cam1", 1, kProfile);
    KM3_CHECK(!second.ok());
    KM3_CHECK(second.code() == ErrorCode::EDeviceBusy);
    KM3_CHECK_EQ(registry.active(), static_cast<std::size_t>(1));
}

KM3_TEST(session_per_camera_limit_is_enforced) {
    SessionRegistry registry(6, 1, 60000);
    KM3_REQUIRE(registry.Open(0, "cam0", 0, kProfile).ok());
    // 总预算还有空位，但同一路已经占满，必须拒绝而不是偷偷开第二条。
    auto again = registry.Open(1, "cam0", 0, kProfile);
    KM3_CHECK(!again.ok());
    KM3_CHECK(again.code() == ErrorCode::EDeviceBusy);
    KM3_REQUIRE(registry.Open(1, "cam1", 1, kProfile).ok());
    KM3_CHECK_EQ(registry.ActiveForCamera(0), 1u);
    KM3_CHECK_EQ(registry.ActiveForCamera(1), 1u);
}

KM3_TEST(session_release_is_idempotent) {
    SessionRegistry registry(2, 1, 60000);
    auto opened = registry.Open(0, "cam0", 0, kProfile);
    KM3_REQUIRE(opened.ok());
    const std::string id = opened.value();
    KM3_CHECK(registry.Release(id));
    KM3_CHECK(registry.Release(id));   // 重复释放不算错误
    KM3_CHECK_EQ(registry.active(), static_cast<std::size_t>(0));
    auto again = registry.Open(1, "cam0", 0, kProfile);
    KM3_CHECK(again.ok());
}

KM3_TEST(session_ttl_expires_and_blocks_touch) {
    SessionRegistry registry(1, 1, 1000);
    auto opened = registry.Open(0, "cam0", 0, kProfile);
    KM3_REQUIRE(opened.ok());
    const std::string id = opened.value();
    KM3_CHECK(registry.Touch(id, 500, 3));
    KM3_CHECK(!registry.Touch(id, 5000, 4));   // 超过 TTL 后再续期必须失败
    KM3_CHECK_EQ(registry.active(), static_cast<std::size_t>(0));
}

KM3_TEST(session_touch_does_not_extend_deadline_before_playing) {
    SessionRegistry registry(1, 1, 1000);
    auto opened = registry.Open(0, "cam0", 0, kProfile);
    KM3_REQUIRE(opened.ok());
    const std::string id = opened.value();
    KM3_CHECK(registry.Touch(id, 900, 1));
    // 首帧前的活动不更新会话期限。
    KM3_CHECK(!registry.Touch(id, 1100, 2));
}

KM3_TEST(session_playing_renews_only_when_sent_frame_count_advances) {
    SessionRegistry registry(2, 1, 1000);
    auto opened = registry.Open(0, "cam0", 0, kProfile);
    auto idle = registry.Open(0, "cam1", 1, kProfile);
    KM3_REQUIRE(opened.ok());
    KM3_REQUIRE(idle.ok());
    const std::string id = opened.value();
    KM3_REQUIRE(registry.Claim(id, 100));
    KM3_REQUIRE(registry.MarkPlaying(id, 500));
    KM3_REQUIRE(registry.Touch(id, 500, 1));
    KM3_CHECK(!registry.Find(idle.value(), 1000).ok());
    KM3_REQUIRE(registry.Touch(id, 1100, 2));
    KM3_CHECK(registry.Touch(id, 2000, 2));
    KM3_CHECK(!registry.Touch(id, 2100, 3));
    KM3_CHECK_EQ(registry.active(), static_cast<std::size_t>(0));
}

KM3_TEST(session_find_after_expiry_returns_not_found) {
    SessionRegistry registry(1, 1, 100);
    auto opened = registry.Open(0, "cam0", 0, kProfile);
    KM3_REQUIRE(opened.ok());
    const std::string id = opened.value();
    KM3_CHECK(registry.Find(id, 50).ok());
    const auto late = registry.Find(id, 200);
    KM3_CHECK(!late.ok());
    KM3_CHECK(late.code() == ErrorCode::ENotFound);
}

KM3_TEST(session_mark_playing_requires_live_session) {
    SessionRegistry registry(1, 1, 1000);
    auto opened = registry.Open(0, "cam0", 0, kProfile);
    KM3_REQUIRE(opened.ok());
    const std::string id = opened.value();
    KM3_CHECK(!registry.MarkPlaying(id, 5));
    KM3_CHECK(registry.Claim(id, 9));
    KM3_CHECK(!registry.Claim(id, 9));
    KM3_CHECK(registry.MarkPlaying(id, 10));
    const auto list = registry.List();
    KM3_REQUIRE(list.size() == 1);
    KM3_CHECK(list[0].state == SessionState::Playing);
    registry.Release(id);
    KM3_CHECK(!registry.MarkPlaying(id, 20));
}

KM3_TEST(session_expire_returns_ids) {
    SessionRegistry registry(4, 1, 1000);
    KM3_REQUIRE(registry.Open(0, "cam0", 0, kProfile).ok());
    KM3_REQUIRE(registry.Open(0, "cam1", 1, kProfile).ok());
    const auto expired = registry.Expire(9000);
    KM3_CHECK_EQ(expired.size(), static_cast<std::size_t>(2));
    KM3_CHECK_EQ(registry.active(), static_cast<std::size_t>(0));
    KM3_CHECK_EQ(registry.total_opened(), static_cast<std::uint64_t>(2));
}

KM3_TEST(status_strings_match_protocol_vocabulary) {
    KM3_CHECK_EQ(std::string(ToString(CameraState::Available)), std::string("available"));
    KM3_CHECK_EQ(std::string(ToString(CameraState::Offline)), std::string("offline"));
    KM3_CHECK_EQ(std::string(ToString(CameraState::Busy)), std::string("busy"));
    KM3_CHECK_EQ(std::string(ToString(CameraState::Fault)), std::string("fault"));
    KM3_CHECK_EQ(std::string(ToString(CameraState::Unsupported)), std::string("unsupported"));
    KM3_CHECK_EQ(std::string(ToString(SessionState::Opening)), std::string("opening"));
    KM3_CHECK_EQ(std::string(ToString(SessionState::Playing)), std::string("playing"));
    KM3_CHECK_EQ(std::string(ToString(SessionState::Ended)), std::string("ended"));
}

KM3_TEST(hub_routes_frames_before_queue_and_resets_one_camera) {
    StreamHub hub;
    hub.Configure(2, 8, 8192, 250000);
    const auto first = hub.Subscribe(0);
    const auto second = hub.Subscribe(1);
    const auto second_viewer = hub.Subscribe(1);
    KM3_REQUIRE(first && second && second_viewer);
    KM3_CHECK(!hub.Subscribe(2));
    const std::uint8_t payload[] = {0, 0, 1, 0x67, 1, 2, 3, 0, 0, 1, 0x68, 4};
    const auto stamp = km3::MonotonicUs();
    hub.Publish(1, true, stamp, payload, sizeof(payload));
    KM3_CHECK_EQ(first->size(), 0u);
    EncodedFrame frame;
    KM3_REQUIRE(second->Pop(frame, std::chrono::milliseconds(10)));
    KM3_CHECK_EQ(frame.camera, 1u);
    KM3_CHECK_EQ(frame.capture_us, stamp);
    KM3_REQUIRE(second_viewer->Pop(frame, std::chrono::milliseconds(10)));
    KM3_CHECK(frame.key);
    hub.Publish(0, true, stamp, payload, sizeof(payload));
    hub.ResetCamera(1);
    KM3_CHECK_EQ(first->size(), 1u);
    std::vector<std::uint8_t> sps, pps;
    KM3_CHECK(!hub.ParameterSets(1, sps, pps));
    KM3_CHECK(hub.ParameterSets(0, sps, pps));
    hub.Unsubscribe(first);
    hub.Unsubscribe(second);
    hub.Unsubscribe(second_viewer);
}

KM3_TEST(plan_rejects_unsafe_latency_budget) {
    KM3_CHECK(!LoadVideoPlanText(PlanJson(CameraJson("cam0"),
               R"("frame_max_age_ms":80,"rtsp_send_timeout_ms":120)")).ok());
    const auto plan = LoadVideoPlanText(PlanJson(CameraJson("cam0"),
        R"("frame_max_age_ms":200,"rtsp_send_timeout_ms":100,"queue_max_bytes":200000)"));
    KM3_REQUIRE(plan.ok());
    KM3_CHECK_EQ(plan.value().frame_max_age_ms, 200u);
    KM3_CHECK_EQ(plan.value().rtsp_send_timeout_ms, 100u);
    KM3_CHECK_EQ(plan.value().queue_max_bytes, 200000u);
}

KM3_TEST(plan_accepts_fixed_usb_path_and_rejects_duplicate) {
    const std::string path = R"("usb_port_path":"controller:1:1.2","source":"uvc")";
    const auto single = LoadVideoPlanText(PlanJson(CameraJson("cam0", path)));
    KM3_REQUIRE(single.ok());
    KM3_CHECK_EQ(single.value().cameras.front().usb_port_path, std::string("controller:1:1.2"));
    KM3_CHECK(!LoadVideoPlanText(PlanJson(CameraJson("cam0", path) + "," +
                                        CameraJson("cam1", path))).ok());
    KM3_CHECK(!LoadVideoPlanText(PlanJson(CameraJson("cam0",
        R"("usb_port_path":"controller:1:1.2","source":"test")"))).ok());
}

KM3_TEST(socket_deadline_separates_empty_partial_and_fatal_writes) {
    int fd[2] = {-1, -1};
    KM3_REQUIRE(::socketpair(AF_UNIX, SOCK_STREAM, 0, fd) == 0);
    const int send_buffer = 4096;
    KM3_CHECK(::setsockopt(fd[0], SOL_SOCKET, SO_SNDBUF, &send_buffer, sizeof(send_buffer)) == 0);
    const std::vector<std::uint8_t> record(32768, 0);
    auto result =
        WriteSocketRecord(fd[0], record.data(), record.size(), km3::MonotonicUs());
    KM3_CHECK(result.outcome == SocketIo::Deadline);
    KM3_CHECK_EQ(result.accepted, 0u);
    result =
        WriteSocketRecord(fd[0], record.data(), record.size(), km3::MonotonicUs() + 50000);
    KM3_CHECK(result.outcome == SocketIo::Deadline);
    KM3_CHECK(result.accepted > 0 && result.accepted < record.size());
    ::close(fd[1]);
    result = WriteSocketRecord(fd[0], record.data(), 1, km3::MonotonicUs() + 50000);
    KM3_CHECK(result.outcome == SocketIo::Failed);
    KM3_CHECK_EQ(result.accepted, 0u);
    ::close(fd[0]);
}

KM3_TEST_MAIN()
