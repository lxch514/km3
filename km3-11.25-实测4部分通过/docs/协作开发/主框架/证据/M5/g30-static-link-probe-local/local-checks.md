# 静态以太网测试 APK：本地检查

仅执行本地构建和静态检查，未连接设备或发起网络请求。测试须经 `km3_static_link_probe=1` 显式启用。类和方法：`com.km3.console.acceptance.StaticEthernetLinkProbeTest#staticEthernetLinkProbe`。必需参数：`expected_uid`、`expected_app_id_sha256`、`expected_build`、`expected_interface`、`expected_static_address`、`expected_prefix24`、`board_host`、`board_port`、`wait_ms`。状态键：`km3_static_link_public`。

首次启动构建的 shell 命令退出 1：日志目录相对工作目录误置，Gradle 未启动；空目录已移除。随后修正路径并构建成功；最后一次源码修改后重建，`build.log` 记录 `BUILD SUCCESSFUL`，退出 0。`javap.log` 确认测试方法为 public final void；`cert.log` 和 `protected.sha256` 记录证书及受保护文件哈希。

冻结目录：`/tmp/km3-mainframework-release-artifacts/m5-g30-static-link-001`，目录内 `SHA256SUMS` 校验退出 0，文件和目录已去除写权限。APK 的实际运行结果和设备验收尚未验证。
