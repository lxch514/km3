# M4 本地 Android 渲染环境

2026-11-06：SDK 包和独立 AVD 已准备，但软件模拟器在 180 秒内没有完成启动，无法作为本轮原生界面截图环境。`emulator-5564` 曾被隔离 ADB 识别为 `offline`，`sys.boot_completed=1` 未出现；这不证明模拟器永远无法启动。真实设备上的视觉验收仍待后续进行，本结果不构成 G30 证据。

- SDK：`/home/zakiu/Android/Sdk`。安装 `emulator` 37.2.13（build 16740729）及 `system-images;android-34;default;x86_64`，镜像 revision 2、API 34、extension 7。已安装包的 `package.xml` SHA-256 和 `source.properties` 保存在证据目录。
- 安装命令：`sdkmanager --sdk_root=/home/zakiu/Android/Sdk --channel=0 --install 'emulator' 'system-images;android-34;default;x86_64' </dev/null`；退出码 0，未自动接受许可证。安装期间观察到下载文件名 `emulator-linux_x64-16740729.zip`、`x86_64-34_r04.zip`；sdkmanager 输出日志为空，未记录下载 URL 或归档完整哈希。
- AVD：`ANDROID_AVD_HOME=/tmp/km3-m4-emulator-20261106/avd avdmanager create avd --name km3_m4_api34 --package 'system-images;android-34;default;x86_64' --device pixel_2 </dev/null`；退出码 0。AVD 和工作目录均位于 `/tmp/km3-m4-emulator-20261106`。
- 隔离 ADB：`ANDROID_USER_HOME=/tmp/km3-m4-emulator-20261106/android-user adb -L tcp:localhost:5038 start-server`；服务器启动成功。操作显式指定 `-L tcp:localhost:5038 -s emulator-5564`。隔离服务器已在确认 UID、PID 和 5038 socket 后使用 `adb -P 5038 kill-server` 停止（退出码 0）；原 PID 已不存在且 5038 无监听。未停止或重启已有 ADB 服务器。
- 启动命令：`ANDROID_USER_HOME=/tmp/km3-m4-emulator-20261106/android-user ANDROID_AVD_HOME=/tmp/km3-m4-emulator-20261106/avd ANDROID_ADB_SERVER_PORT=5038 /home/zakiu/Android/Sdk/emulator/emulator -avd km3_m4_api34 -port 5564 -no-accel -gpu swiftshader_indirect -no-window -no-audio -no-snapshot -no-boot-anim`。启动日志显示 1080×1920、420 dpi 的模拟显示设置，不能视作已验收的屏幕参数。模拟器使用软件 TCG，未更改 KVM 权限。日志记录其尝试读取默认目录 `emu-update-last-check.ini` 失败。
- 检查：以隔离 ADB 和明确 serial 每 5 秒读取 `sys.boot_completed`，`timeout 180` 返回 124；其间 `get-state` 返回 `offline`。启动进程已停止，进程检查未见该 AVD/QEMU 进程。首次后台进程因启动终端结束而退出，随后在持续会话中执行了上述完整 180 秒检查。

原始安装、AVD、ADB、模拟器和检查日志及退出码见 [render-env](证据/M4/render-env/)；空日志也原样保留。
