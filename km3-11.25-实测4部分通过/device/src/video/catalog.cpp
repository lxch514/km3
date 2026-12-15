/**
 * @file catalog.cpp
 * @brief 相机目录快照：真实状态 → Capabilities.cameras，并按 IPC 周期上报。
 * @hardware 无
 * @note 只上报元数据与状态。首帧、码率这些运行指标由会话端点与日志负责，
 *       目录里不承诺"在线即能播"——能否播放要客户端申请会话并收到首帧才算。
 */
#include "km3/video/catalog.hpp"

#include <chrono>
#include <string>
#include <thread>

#include <zmq.h>

#include "km3/clock.hpp"
#include "km3/core/command_processor.hpp"
#include "km3/core/log_retention.hpp"
#include "km3/error_code.hpp"

namespace km3::video {

namespace {

const char* ErrorCodeFor(CameraState state) {
    switch (state) {
        case CameraState::Available:
            return "";
        case CameraState::Busy:
            return km3::ToString(ErrorCode::EDeviceBusy);
        case CameraState::Fault:
            return km3::ToString(ErrorCode::EDeviceError);
        case CameraState::Unsupported:
            return km3::ToString(ErrorCode::EIncompatibleVersion);
        case CameraState::Offline:
            return km3::ToString(ErrorCode::EDeviceOffline);
    }
    return km3::ToString(ErrorCode::EDeviceOffline);
}

}  // namespace

protocol::Capabilities BuildCameraCatalog(const VideoPlan& plan, const StreamHub& hub,
                                          const SessionRegistry& sessions) {
    protocol::Capabilities capabilities;
    capabilities.set_protocol_version("1.0");
    capabilities.set_dictionary_version(1);
    for (std::size_t index = 0; index < plan.cameras.size(); ++index) {
        const CameraSpec& spec = plan.cameras[index];
        const CameraStatus status = hub.Status(static_cast<std::uint32_t>(index));
        const std::uint32_t used = sessions.ActiveForCamera(static_cast<std::uint32_t>(index));
        CameraState state = status.state;
        if (state == CameraState::Available && plan.max_sessions_per_camera != 0 &&
            used >= plan.max_sessions_per_camera) {
            state = CameraState::Busy;
        }
        auto* entry = capabilities.add_cameras();
        entry->set_camera_id(spec.id);
        entry->set_label(spec.label);
        entry->set_position(spec.position);
        entry->set_state(ToString(state));
        entry->set_error_code(ErrorCodeFor(state));
        entry->set_max_sessions(plan.max_sessions_per_camera);
        // profile 只有一路真的跑起来之后才有意义；离线时不发 profile，避免客户端拿档位当承诺。
        if (status.encoding) {
            auto* profile = entry->add_profiles();
            profile->set_profile_id(MakeProfileId(spec));
            profile->set_width(status.width);
            profile->set_height(status.height);
            profile->set_fps(status.fps);
            profile->set_bitrate_kbps(spec.bitrate_kbps);
            profile->set_codec("h264");
            profile->set_transport("rtsp");
        }
    }
    capabilities.set_max_total_video_sessions(plan.max_total_sessions);
    return capabilities;
}

protocol::Capabilities BuildCameraCatalog(const DeviceConfig& config) {
    protocol::Capabilities capabilities;
    capabilities.set_protocol_version("1.0");
    capabilities.set_dictionary_version(1);
    for (const auto& camera : config.cameras) {
        auto* entry = capabilities.add_cameras();
        entry->set_camera_id(camera.id);
        entry->set_label(camera.id);
        entry->set_state(ToString(CameraState::Unsupported));
        entry->set_error_code("ECOMMAND_REJECTED");
        entry->set_max_sessions(0);
    }
    capabilities.set_max_total_video_sessions(0);
    return capabilities;
}

int RunCatalogPublisher(const DeviceConfig& config, const VideoPlan& plan, const StreamHub& hub,
                        const SessionRegistry& sessions, const std::string& boot_id,
                        std::atomic<bool>& running) {
    if (config.ipc.video_endpoint.empty()) {
        // 单模块调试时没有 core 在跑，没有端点不是错误。
        std::fprintf(stderr, "km3-video: ipc.video_endpoint 为空，跳过目录上报（单模块模式）\n");
        return 0;
    }
    void* context = zmq_ctx_new();
    if (context == nullptr) {
        return 1;
    }
    void* socket = zmq_socket(context, ZMQ_PUSH);
    if (socket == nullptr) {
        zmq_ctx_term(context);
        return 1;
    }
    const int linger = 0;
    const int timeout = 0;
    const int hwm = 2;
    zmq_setsockopt(socket, ZMQ_LINGER, &linger, sizeof(linger));
    zmq_setsockopt(socket, ZMQ_SNDTIMEO, &timeout, sizeof(timeout));
    zmq_setsockopt(socket, ZMQ_SNDHWM, &hwm, sizeof(hwm));
    if (zmq_connect(socket, config.ipc.video_endpoint.c_str()) != 0) {
        zmq_close(socket);
        zmq_ctx_term(context);
        return 1;
    }
    std::uint64_t sequence = 0;
    while (running.load()) {
        if (!core::RotateProcessLog(config.storage).ok()) {
            zmq_close(socket);
            zmq_ctx_term(context);
            return 1;
        }
        protocol::Message message;
        message.set_type(protocol::STATUS_REPORT);
        message.set_id(core::NewUuidV4());
        message.set_ts_us(WallClockUs());
        auto* status = message.mutable_status();
        status->set_device_id(config.device_id);
        status->set_boot_id(boot_id);
        status->set_sample_seq(++sequence);
        status->set_schema_version(1);
        status->set_sample_mono_us(MonotonicUs());
        status->set_received_mono_us(status->sample_mono_us());
        status->set_clock_domain("device_monotonic");
        status->set_validity(protocol::VALIDITY_VALID);
        status->set_max_age_ms(plan.catalog_valid_for_ms);
        status->set_mode("video");
        *status->mutable_capabilities() = BuildCameraCatalog(plan, hub, sessions);
        const auto bytes = message.SerializeAsString();
        // 目录快照重复发送是幂等的；命令结果不走这条通道。
        (void)zmq_send(socket, bytes.data(), bytes.size(), ZMQ_DONTWAIT);
        const auto deadline =
            MonotonicUs() + static_cast<std::uint64_t>(config.status_interval_ms) * 1000U;
        while (running.load() && MonotonicUs() < deadline) {
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
    }
    zmq_close(socket);
    zmq_ctx_term(context);
    return 0;
}

}  // namespace km3::video
