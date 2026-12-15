# 云卓官方 SDK 示例快照

四个官方仓库的固定快照供独立参考，未接入本项目构建；快照本体不入库。首次从仓库根目录运行 `python3 -I tools/fetch_third_party.py --apply` 拉取；不加 `--apply` 或使用 `--dry-run` 仅预览，可用 `--snapshot NAME` 指定快照（可重复）。下表链接拉取后才可用。原始导入日期为 2026-11-06（上海时区）。完整来源、提交、文件数、字节数、符号链接、许可证文件与二进制依赖清单见 [sources.json](sources.json)。

| 快照 | 用途与入口 | 版本与构建文件记录 |
| --- | --- | --- |
| [rcsdk-demo](rcsdk-demo/README.md) | 遥控器 SDK；源码见 `app/src/main/java/com/skydroid/rcsdkdemo/`，库见 `app/libs/` | README 记载 v1.8.0 起支持 G30；当前 SDK v1.9.2。minSdk 24、compileSdk 32、Gradle 7.3.3、AGP 7.2.1、Java 源码目标 8；最低 JDK 未注明 |
| [fpv-player-demo](fpv-player-demo/README.md) | 图传播放器；入口 `app/src/main/java/com/skydroid/fpvplayerdemo/MainActivity.kt`，库见 `app/libs/` | minSdk 21、compileSdk 32、Gradle 7.3.3、AGP 7.2.2、Java 源码目标 8；最低 JDK 未注明 |
| [g11](g11/README.md) | G11 HAL SDK；入口 `app/main.c`，原生库见 `package/lib/`、`VideoPlayer/lib/` | 非 Android 示例；README 推荐 Ubuntu 18.04 和 ARM 交叉工具链 gcc-arm-8.2，Android/Gradle/JDK 不适用 |
| [SkydroidDemo](SkydroidDemo/README.md) | H16/H30 Android 示例；入口见 `h16/src/main/java/com/skydroid/h16/MainActivity.kt`、`h30/src/main/java/com/skydroid/h30/MainActivity.kt`；库见 `h30/libs/` 与各模块 `src/main/jniLibs/` | 两模块 minSdk 21、compileSdk 32、Gradle 7.4、AGP 7.2.2；H30 Java 源码目标 8，最低 JDK 未注明 |

G11、H16 和 H30 示例不能据此认定可在 G30 直接运行。所有示例均未运行 Gradle、应用或设备验收；SDK 兼容性及现场功能尚待验证。G11 快照包含上游已跟踪的构建目录和产物（例如 `app/lvgl/freetype-2/objs/`），是原仓库内容，不代表本次构建或验收。G11 README 中另有工具链下载要求，未下载或执行。三个 Android 仓库未发现许可证文件；G11 包含多个许可证文件，适用范围请查阅原文。未提供许可证并不意味着许可为 MIT 或允许再授权。

`SHA256SUMS` 覆盖四个快照中每个常规文件，路径相对此目录；全部拉取后可在本目录运行 `sha256sum -c SHA256SUMS`。索引文件本身和符号链接不包含在校验表中，符号链接目标列于 `sources.json`。拉取脚本校验固定提交和清单，已有内容不一致时拒绝覆盖。
