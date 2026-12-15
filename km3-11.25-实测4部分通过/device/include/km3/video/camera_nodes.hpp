#pragma once
/**
 * @file camera_nodes.hpp
 * @brief 枚举摄像头节点和物理机位。
 * @hardware TL3588 USB HUB 上的 UVC 摄像头（MJPG）
 * @note 正式机位绑定使用控制器和 USB 物理端口链。
 */
#include <string>
#include <vector>

namespace km3::video {

struct UsbCameraNode {
    std::string node;      // /dev/videoN
    int bus = 0;
    std::string devpath;   // 端口链
    std::string usb_port_path;
    std::string name;
    std::string serial;
};

// 稳定排序判据：总线号升序，再按端口路径逐段数值升序。
// 逐段数值比较是必须的——按字符串比 "1.10" 会排到 "1.9" 前面。
bool UsbCameraOrderLess(int bus_a, const std::string& devpath_a, int bus_b,
                        const std::string& devpath_b);

// 生成控制器、USB 代次及端口链组成的机位选择器。
std::string UsbPortPath(int bus, const std::string& devpath);

// 枚举支持 MJPG 采集的 UVC 节点，已按稳定顺序排好。非 Linux 返回空。
std::vector<UsbCameraNode> EnumerateMjpegCameras();

}  // namespace km3::video
