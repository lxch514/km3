#!/usr/bin/env python3
"""
@file camera_topology_probe.py
@brief 按 USB 拓扑列出 UVC 摄像头，并给出 cameras[] 建议片段。
@hardware RK3588 + USB HUB + UVC 摄像头（MJPG）
@note 只读探测，支持在 libuvc 占用接口时枚举物理机位。
"""

import argparse
import json
import os
import re
import subprocess
import sys
from pathlib import Path

VIDEO4LINUX = "/sys/class/video4linux"


def read_line(path):
    try:
        with open(path, "r") as handle:
            return handle.readline().strip()
    except OSError:
        return ""


def find_usb_dir(sys_dir):
    """从 /sys/class/video4linux/videoN/device 往上找到带 busnum+devpath 的那层。"""
    probe = os.path.realpath(os.path.join(sys_dir, "device"))
    while probe and probe != "/":
        if os.path.exists(os.path.join(probe, "busnum")) and os.path.exists(
            os.path.join(probe, "devpath")
        ):
            return probe
        probe = os.path.dirname(probe)
    return ""


def split_devpath(text):
    parts = []
    for chunk in text.split("."):
        try:
            parts.append(int(chunk))
        except ValueError:
            parts.append(0)
    return parts


USB_DEVICES = Path("/sys/bus/usb/devices")


def usb_port_path(bus, devpath):
    """生成与设备端一致的物理机位选择器。"""
    if not bus or not devpath:
        return ""
    root = USB_DEVICES / ("usb%d" % bus)
    try:
        controller = root.resolve(strict=True).parent
    except OSError:
        return ""
    if controller.name.startswith("xhci-hcd."):
        controller = controller.parent
    version = read_line(root / "version")
    return "%s:%s:%s" % (controller.name, version[0], devpath) if version else ""


def collect_uvc_ports():
    """从 USB 视频控制接口取机位，不要求 V4L2 节点存在。"""
    ports = {}
    for interface in USB_DEVICES.glob("*:*"):
        if (read_line(interface / "bInterfaceClass") != "0e" or
                read_line(interface / "bInterfaceSubClass") != "01"):
            continue
        device = USB_DEVICES / interface.name.split(":", 1)[0]
        bus = int(read_line(device / "busnum") or 0)
        devpath = read_line(device / "devpath")
        port = usb_port_path(bus, devpath)
        if not port:
            continue
        ports[port] = {
            "usb_port_path": port,
            "bus": bus,
            "devpath": devpath,
            "vid_pid": "%s:%s" % (read_line(device / "idVendor"), read_line(device / "idProduct")),
        }
    return sorted(ports.values(), key=lambda item: (item["bus"], split_devpath(item["devpath"])))


def list_formats(node):
    """返回 {(width, height): [fps, ...]}，只取 MJPG；v4l2-ctl 缺失时返回 None。"""
    try:
        output = subprocess.run(
            ["v4l2-ctl", "--list-formats-ext", "-d", node],
            capture_output=True,
            text=True,
            timeout=10,
        ).stdout
    except (OSError, subprocess.SubprocessError):
        return None

    formats = {}
    is_mjpg = False
    size = None
    for raw in output.splitlines():
        line = raw.strip()
        if line.startswith("["):
            is_mjpg = "MJPEG" in line or "MJPG" in line
            size = None
            continue
        if not is_mjpg:
            continue
        match = re.search(r"Size: Discrete (\d+)x(\d+)", line)
        if match:
            size = (int(match.group(1)), int(match.group(2)))
            formats.setdefault(size, [])
            continue
        match = re.search(r"Interval: Discrete [\d.]+s \((\d+(?:\.\d+)?) fps\)", line)
        if match and size is not None:
            formats[size].append(float(match.group(1)))
    return formats


def isoc_budget(vid, pid):
    """解析 lsusb -v，取该设备等时端点 wMaxPacketSize 的最大值（字节/微帧）。

    wMaxPacketSize 的高两位是 USB2.0 的 high-bandwidth 倍数，必须一起乘回去：
    lsusb 打印的 "1024 bytes" 在 0x1400 这种描述符下实际是 1024 x 3 = 3072 字节/微帧，
    漏掉倍数会把额度算小三倍，进而把"一条总线能带几路"算多三倍。
    """
    try:
        output = subprocess.run(
            ["lsusb", "-v", "-d", "%s:%s" % (vid, pid)],
            capture_output=True,
            text=True,
            timeout=15,
        ).stdout
    except (OSError, subprocess.SubprocessError):
        return None
    best = 0
    for match in re.finditer(r"wMaxPacketSize\s+0x([0-9a-fA-F]+)", output):
        raw = int(match.group(1), 16)
        payload = (raw & 0x7FF) * (1 + ((raw >> 11) & 0x03))
        best = max(best, payload)
    return best or None


def collect():
    cameras = []
    if not os.path.isdir(VIDEO4LINUX):
        return cameras
    for name in sorted(os.listdir(VIDEO4LINUX)):
        sys_dir = os.path.join(VIDEO4LINUX, name)
        index = read_line(os.path.join(sys_dir, "index"))
        if index not in ("", "0"):
            continue  # UVC 一个功能两个节点，只要 index 0
        usb_dir = find_usb_dir(sys_dir)
        if not usb_dir:
            continue  # 板载 HDMI-RX 等非 USB 节点，不参与编号
        vid = read_line(os.path.join(usb_dir, "idVendor"))
        pid = read_line(os.path.join(usb_dir, "idProduct"))
        speed = read_line(os.path.join(usb_dir, "speed"))
        node = "/dev/" + name
        cameras.append(
            {
                "node": node,
                "name": read_line(os.path.join(sys_dir, "name")),
                "bus": int(read_line(os.path.join(usb_dir, "busnum")) or 0),
                "devpath": read_line(os.path.join(usb_dir, "devpath")),
                "speed_mbps": int(float(speed)) if speed else 0,
                "vid": vid,
                "pid": pid,
                "serial": read_line(os.path.join(usb_dir, "serial")),
                "formats": list_formats(node),
                "isoc_budget": isoc_budget(vid, pid),
            }
        )
    cameras.sort(key=lambda item: (item["bus"], split_devpath(item["devpath"])))
    return cameras


def pick_profile(formats):
    """优先 1280x720p30，退 1920x1080p30，再退第一组可用档位。"""
    if not formats:
        return None
    for wanted in ((1280, 720), (1920, 1080)):
        if wanted in formats and formats[wanted]:
            fps = max(formats[wanted])
            return wanted[0], wanted[1], int(min(fps, 30))
    size = max(formats.keys())
    return size[0], size[1], int(min(max(formats[size] or [30]), 30))


def main():
    parser = argparse.ArgumentParser(description="UVC 摄像头 USB 拓扑探测")
    parser.add_argument("--uvc-ports", action="store_true", help="从 sysfs 列出 UVC 物理机位")
    parser.add_argument("--json", action="store_true", help="只输出 cameras[] 建议片段")
    parser.add_argument("--prefix", default="cam", help="建议 id 的前缀")
    args = parser.parse_args()

    if args.uvc_ports:
        ports = collect_uvc_ports()
        if args.json:
            print(json.dumps({"usb_ports": ports}, ensure_ascii=False, indent=2))
        else:
            for port in ports:
                print("%s  %s" % (port["usb_port_path"], port["vid_pid"]))
        return 0 if ports else 1

    cameras = collect()
    if not cameras:
        if args.json:
            print(json.dumps({"cameras": []}, ensure_ascii=False, indent=2))
        else:
            print("未发现 UVC 摄像头（/dev/video* 只有板载节点时属正常）。")
        return 1

    if args.json:
        snippet = []
        for ordinal, item in enumerate(cameras):
            profile = pick_profile(item["formats"])
            if profile is None:
                continue
            width, height, fps = profile
            snippet.append(
                {
                    "id": "%s_%d" % (args.prefix, ordinal),
                    "label": "第%d路" % (ordinal + 1),
                    "index": ordinal,
                    "resolution": "%dx%d" % (width, height),
                    "fps": fps,
                    "pixel_format": "MJPG",
                    "bitrate_kbps": 2000,
                    "source": "v4l2",
                }
            )
        print(json.dumps({"cameras": snippet}, ensure_ascii=False, indent=2))
        return 0

    print("共 %d 路 UVC" % len(cameras))
    print("%-4s %-13s %-5s %-4s %-6s %-10s %s" % ("序号", "节点", "总线", "路径", "速率", "VID:PID", "名称"))
    for ordinal, item in enumerate(cameras):
        print(
            "%-4d %-13s %-5d %-4s %-6s %-10s %s"
            % (
                ordinal,
                item["node"],
                item["bus"],
                item["devpath"] or "-",
                "%dM" % item["speed_mbps"],
                "%s:%s" % (item["vid"], item["pid"]),
                item["name"],
            )
        )

    print("")
    for ordinal, item in enumerate(cameras):
        rate = "未知"
        if item["isoc_budget"]:
            rate = "%.1f MB/s" % (item["isoc_budget"] * 8000 / 1000000.0)
        formats = item["formats"]
        summary = "v4l2-ctl 不可用，未读取档位"
        if formats is not None:
            summary = "，".join(
                "%dx%d@%s" % (size[0], size[1], "/".join("%g" % f for f in sorted(fps)))
                for size, fps in sorted(formats.items(), reverse=True)
            ) or "无 MJPG 档位"
        print("[%d] %s 单路等时额度 %s  MJPG: %s" % (ordinal, item["node"], rate, summary))

    print("")
    buses = {}
    for item in cameras:
        buses.setdefault(item["bus"], []).append(item)
    for bus in sorted(buses):
        members = buses[bus]
        print("总线 %d：%d 只（%s）→ MJPG 只能同时 1 路"
              % (bus, len(members), "，".join(item["node"] for item in members)))
    print("提示：一条 480M 总线实测只够 1 路 MJPG（摄像头固定索要 Alt 7 = 3072 字节/微帧，"
          "与分辨率无关）；要同总线多路，把 pixel_format 换成 YUYV 并降分辨率。")

    slow = [item for item in cameras if item["speed_mbps"] < 5000]
    if slow:
        print("")
        print("注意：以下节点没跑在 SuperSpeed（%s），多路并发会挤在 480M 总线上：" %
              "，".join(item["node"] for item in slow))
        for item in slow:
            print("  %s 速率 %dM 路径 %s" % (item["node"], item["speed_mbps"], item["devpath"]))
    return 0


if __name__ == "__main__":
    sys.exit(main())
