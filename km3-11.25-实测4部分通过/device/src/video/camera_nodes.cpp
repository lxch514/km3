/**
 * @file camera_nodes.cpp
 * @brief 观察 UVC 节点与 USB 物理拓扑。
 * @hardware RK3588 USB HUB + UVC 摄像头（MJPG）
 * @note 枚举只查询采集节点能力，不启动采集流。
 */
#include "km3/video/camera_nodes.hpp"

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <fstream>

#if defined(__linux__)
#include <fcntl.h>
#include <linux/videodev2.h>
#include <sys/ioctl.h>
#include <unistd.h>
#endif

namespace km3::video {

namespace {

namespace fs = std::filesystem;

std::vector<int> SplitPortPath(const std::string& text) {
    std::vector<int> parts;
    std::string current;
    for (const char ch : text) {
        if (ch == '.') {
            parts.push_back(current.empty() ? 0 : std::atoi(current.c_str()));
            current.clear();
        } else {
            current.push_back(ch);
        }
    }
    if (!current.empty()) {
        parts.push_back(std::atoi(current.c_str()));
    }
    return parts;
}

std::string ReadFirstLine(const fs::path& path) {
    std::ifstream input(path);
    std::string line;
    if (!input || !std::getline(input, line)) {
        return std::string();
    }
    return line;
}

}  // namespace

std::string UsbPortPath(int bus, const std::string& devpath) {
#if defined(__linux__)
    if (bus <= 0 || devpath.empty()) {
        return {};
    }
    std::error_code error;
    const auto root = fs::canonical("/sys/bus/usb/devices/usb" + std::to_string(bus), error);
    if (error) {
        return {};
    }
    auto controller = root.parent_path();
    const std::string driver_node = controller.filename().string();
    if (driver_node.rfind("xhci-hcd.", 0) == 0) {
        controller = controller.parent_path();
    }
    const std::string version = ReadFirstLine(root / "version");
    const auto digit = version.find_first_not_of(" \t");
    if (controller.empty() || digit == std::string::npos) {
        return {};
    }
    return controller.filename().string() + ":" + version[digit] + ":" + devpath;
#else
    (void)bus;
    (void)devpath;
    return {};
#endif
}

bool UsbCameraOrderLess(int bus_a, const std::string& devpath_a, int bus_b,
                        const std::string& devpath_b) {
    if (bus_a != bus_b) {
        return bus_a < bus_b;
    }
    const std::vector<int> left = SplitPortPath(devpath_a);
    const std::vector<int> right = SplitPortPath(devpath_b);
    const std::size_t common = std::min(left.size(), right.size());
    for (std::size_t i = 0; i < common; ++i) {
        if (left[i] != right[i]) {
            return left[i] < right[i];
        }
    }
    return left.size() < right.size();
}

#if defined(__linux__)

namespace {

// UVC 设备一个功能对应两个节点（index 0 出帧、index 1 出元数据），只认 index 0。
bool IsPrimaryNode(const fs::path& sys_dir) {
    const std::string index = ReadFirstLine(sys_dir / "index");
    return index.empty() || index == "0";
}

bool SupportsMjpeg(const std::string& node) {
    const int fd = ::open(node.c_str(), O_RDWR | O_NONBLOCK);
    if (fd < 0) {
        return false;
    }
    bool ok = false;
    v4l2_capability capability = {};
    if (::ioctl(fd, VIDIOC_QUERYCAP, &capability) == 0 &&
        (capability.device_caps & V4L2_CAP_VIDEO_CAPTURE) != 0) {
        for (std::uint32_t index = 0;; ++index) {
            v4l2_fmtdesc format = {};
            format.index = index;
            format.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
            if (::ioctl(fd, VIDIOC_ENUM_FMT, &format) != 0) {
                break;
            }
            if (format.pixelformat == V4L2_PIX_FMT_MJPEG) {
                ok = true;
                break;
            }
        }
    }
    ::close(fd);
    return ok;
}

}  // namespace

std::vector<UsbCameraNode> EnumerateMjpegCameras() {
    std::vector<UsbCameraNode> found;
    std::error_code error;
    for (const auto& entry : fs::directory_iterator("/sys/class/video4linux", error)) {
        const fs::path sys_dir = entry.path();
        if (!IsPrimaryNode(sys_dir)) {
            continue;
        }
        const fs::path device = sys_dir / "device";
        if (!fs::exists(device, error)) {
            continue;
        }
        fs::path usb_dir;
        for (fs::path probe = fs::canonical(device, error); !probe.empty();
             probe = probe.parent_path()) {
            if (fs::exists(probe / "busnum", error) && fs::exists(probe / "devpath", error)) {
                usb_dir = probe;
                break;
            }
            if (probe == probe.root_path()) {
                break;
            }
        }
        if (usb_dir.empty()) {
            continue;   // 非 USB 节点（板载 HDMI-RX 等）不参与编号
        }
        UsbCameraNode camera;
        camera.node = "/dev/" + sys_dir.filename().string();
        camera.bus = std::atoi(ReadFirstLine(usb_dir / "busnum").c_str());
        camera.devpath = ReadFirstLine(usb_dir / "devpath");
        camera.usb_port_path = UsbPortPath(camera.bus, camera.devpath);
        camera.serial = ReadFirstLine(usb_dir / "serial");
        camera.name = ReadFirstLine(sys_dir / "name");
        if (!SupportsMjpeg(camera.node)) {
            continue;
        }
        found.push_back(std::move(camera));
    }
    std::sort(found.begin(), found.end(), [](const UsbCameraNode& a, const UsbCameraNode& b) {
        return UsbCameraOrderLess(a.bus, a.devpath, b.bus, b.devpath);
    });
    return found;
}

#else

std::vector<UsbCameraNode> EnumerateMjpegCameras() {
    return {};
}

#endif

}  // namespace km3::video
