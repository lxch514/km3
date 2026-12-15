#!/usr/bin/env python3
"""列出当前已插入的 UVC 相机及其 usb_port_path（格式：控制器:USB代次:端口链）。

摄像头走 libuvc 直读 USB，不产生 /dev/video*；因此按 USB 接口类 0x0e(video) 枚举。
链路算法与 device/src/video/camera_nodes.cpp 的 UsbPortPath() 一致：
  控制器  = usbN 的父目录名，若以 xhci-hcd. 开头再上跳一层
  USB代次 = /sys/bus/usb/devices/usbN/version 的首位数字
  端口链  = usb 设备的 devpath
"""
import glob
import os


def interface_classes(device_dir):
    """返回该 USB 设备的 (类, 子类) 集合。"""
    out = set()
    for iface in glob.glob(os.path.join(device_dir, "*:*.*")):
        try:
            cls = open(os.path.join(iface, "bInterfaceClass")).read().strip()
            sub = open(os.path.join(iface, "bInterfaceSubClass")).read().strip()
        except OSError:
            continue
        out.add((cls.lower(), sub.lower()))
    return out


rows = []
for dev in glob.glob("/sys/bus/usb/devices/*"):
    if os.path.basename(dev).startswith("usb"):
        continue
    classes = interface_classes(dev)
    # 0e/01 = Video Control，0e/02 = Video Streaming
    if not any(cls == "0e" for cls, _ in classes):
        continue
    try:
        bus = int(open(os.path.join(dev, "busnum")).read().strip())
        chain = open(os.path.join(dev, "devpath")).read().strip()
        vid = open(os.path.join(dev, "idVendor")).read().strip()
        pid = open(os.path.join(dev, "idProduct")).read().strip()
    except OSError:
        continue
    root = os.path.realpath("/sys/bus/usb/devices/usb%d" % bus)
    ctrl = os.path.dirname(root)
    if os.path.basename(ctrl).startswith("xhci-hcd."):
        ctrl = os.path.dirname(ctrl)
    ver = open(os.path.join(root, "version")).read().strip()
    rows.append(("%s:%s:%s" % (os.path.basename(ctrl), ver[0], chain), vid, pid, chain))

for port, vid, pid, chain in sorted(rows):
    print("%-28s  %s:%s  端口链=%s" % (port, vid, pid, chain))

if not rows:
    print("（当前没有检测到 UVC 摄像头）")
