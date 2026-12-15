#pragma once
/**
 * @file catalog.hpp
 * @brief 相机目录：把真实探测/配置状态映射成协议里的 Capabilities.cameras。
 * @note 未连接、未探测、启动失败一律报 offline/fault。配置里写了一路不等于它在线；
 *       目录只描述元数据，不打开摄像头、不启动录像。字段取值与 km3.proto 的
 *       CameraCapability 一一对应，客户端据此决定能不能申请会话。
 */
#include <atomic>
#include <string>

#include "km3.pb.h"
#include "km3/config.hpp"
#include "km3/video/video_hub.hpp"
#include "km3/video/video_plan.hpp"
#include "km3/video/video_session.hpp"

namespace km3::video {

protocol::Capabilities BuildCameraCatalog(const VideoPlan& plan, const StreamHub& hub,
                                          const SessionRegistry& sessions);

/** 兼容入口：只有配置、没有运行期 hub 与会话时用。
 *
 *  按配置列一份"未探测"的元数据目录：每路都是 unsupported、会话上限 0，不把配置当在线。
 *  正式链路由 video_runtime 走上面带 plan/hub/sessions 的版本；这个入口只为仍在用旧签名
 *  的调用方保留（如 core 侧的目录断言），行为与引入真实状态之前一致。
 */
protocol::Capabilities BuildCameraCatalog(const DeviceConfig& config);

// 周期发布目录快照给 km3-core（IPC）。endpoint 为空时直接返回 0，不启动线程。
int RunCatalogPublisher(const DeviceConfig& config, const VideoPlan& plan, const StreamHub& hub,
                        const SessionRegistry& sessions, const std::string& boot_id,
                        std::atomic<bool>& running);

}  // namespace km3::video
