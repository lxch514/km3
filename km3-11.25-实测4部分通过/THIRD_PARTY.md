# Third-party components

## 六叶树 USBCANFD-Mini SDK

- 来源：用户提供的 `/home/zakiu/lys-sdk`；入库位置：`device/vendor/lys-sdk/`。
- 来源比对：仅只读导出 km2-x `a0176d7:THIRD_PARTY.md`，四个 SHA256 一致。
- 许可证未附带，用户 2026-11-11 决定入库（私有仓库）。不据此推定公开再分发授权。
- 用途：独立机身抬降台架的经典 CAN / CAN FD USB 传输；不接生产服务。
- `include/lyscan.h`：`5ef84725b37dad7781f952fef33d74f5185d9dd59565e9ecf09b72c3339a791d`
- `lib/liblyscan.so`：`ac9128608479af6a50fa26c85a1f7e8cec79e8e88a53cc8318a070e06bceb071`
- `lib/liblyscan.a`：`3f2a5bdff537c17580fad17a77fa38163d44c0bc2cd521a7684b6ff1e7379b81`
- `lib/libusb-1.0.a`：`360f4e777a22a80d3c34e12c827279a4a9c26d8337fe3e75f5aff59b4e423be7`

SDK 只有 AArch64；宿主使用注入的假函数表。共享库方案链接动态 LYS 库和
板上系统 `libusb-1.0.so.0`，不将非 PIC 静态 USB 库链接进共享库。

传输集成使用共享的进程间租约目录协调辅助进程，SDK 原始字节不作修改。
租约仅保护遵守同一协议的调用方，不代替 SDK 的 USB 占用机制，也不证明
厂商 SDK 的调用有硬 deadline。此快照的序列号输出缺失仍按拒绝打开处理。
