/**
 * @file main.cpp
 * @brief km3-video 进程入口：只负责解析参数、通过配置门槛、装配并等待视频运行体。
 * @hardware UVC 摄像头（MJPG）+ TL3588 VPU
 * @note 具体采集/编码/会话/传输全在 km3::video::VideoRuntime 里；
 *       本文件刻意保持框架原有形态，不做业务逻辑。
 *       --standalone 只用于单模块调试：跳过整机网络/安全/IPC 门槛，
 *       不带该参数时行为与原入口一致（ValidateRuntimeConfig 全量校验）。
 */
#include "km3/video/video_runtime.hpp"
#include <atomic>
#include <csignal>
#include <cstdio>
#include <string>
namespace {
std::atomic<bool> g_running{true};
void HandleSignal(int) {
    g_running.store(false);
}
}  // namespace
int main(int argc, char** argv) {
    std::setvbuf(stdout, nullptr, _IOLBF, 0);
    if (argc < 3 || argc > 4 || std::string(argv[1]) != "--config") {
        std::fprintf(stderr, "用法: km3-video --config FILE [--standalone]\n");
        return 2;
    }
    const bool standalone = argc == 4 && std::string(argv[3]) == "--standalone";
    auto loaded = km3::LoadConfigFile(argv[2]);
    if (!loaded) {
        std::fprintf(stderr, "km3-video 配置读取失败\n");
        return 2;
    }
    if (loaded.value().storage.recording_enabled ||
        (!standalone && !km3::ValidateRuntimeConfig(loaded.value()))) {
        std::fprintf(stderr, "video 配置无效；本里程碑不提供录像\n");
        return 2;
    }
    if (standalone) {
        std::fprintf(stderr, "km3-video: 单模块调试模式，跳过整机配置校验，不得用于正式部署\n");
    }
    std::signal(SIGINT, HandleSignal);
    std::signal(SIGTERM, HandleSignal);
    km3::video::VideoRuntime runtime(loaded.value(), std::string(argv[2]));
    if (!runtime.Start()) {
        return 2;
    }
    std::printf("km3-video 启动：多路采集与会话端点就绪，录像关闭\n");
    runtime.Wait(g_running);
    std::printf("km3-video 已退出\n");
    return 0;
}
