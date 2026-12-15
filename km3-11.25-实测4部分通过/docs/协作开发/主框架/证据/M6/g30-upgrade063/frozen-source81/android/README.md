# android — 上位机控制台（云卓 G30）

Android 原生应用，Kotlin + Jetpack Compose。架构见 `docs/架构设计/前端程序架构.md`。

云卓遥控器和视频 SDK 的厂家示例见 [G30 资料索引](../docs/硬件手册/G30/README.md)，
原始快照及来源记录见 [第三方示例索引](../third_party/skydroid/README.md)。
这些示例尚未接入本 Android 业务，也未构建或实机验证。

用户提供的 G30 ADB 地址为 `192.168.0.199:1234`，可用
`adb connect 192.168.0.199:1234` 连接；2026-11-06 用户允许授权后，
本机定向 shell 读取成功。系统型号字段为通用平台名称，未独立确认 G30 型号；
命令及状态详见 [G30 连接说明](../docs/硬件手册/G30/README.md#adb-连接)。

## 与仓库其他部分的关系

- **协议定义共用**：`app/src/main/proto` 是指向 `../../../../device/proto` 的**符号链接**，
  由 `protobuf-javalite` 生成 Kotlin 代码。**不要在本目录另写一份 proto**——
  它是设备端与上位机共用的唯一协议契约，复制一份立刻产生两份真相。
- **不使用 JNI / NDK**。协议解析在 Kotlin 侧完成即可。

> 为什么用符号链接而不是在 `build.gradle.kts` 里配源集：protobuf-gradle-plugin
> 把 `proto` 作为**运行时扩展**挂到 `AndroidSourceSet`，而 Gradle 的 Kotlin DSL
> 不为 `NamedDomainObjectContainer` 元素的扩展生成访问器。三种 DSL 写法均实测失败
> （`Unresolved reference: proto` / `srcDir`）。`src/main/proto` 本就是该插件的
> 默认源目录，链接进去即可，无需任何 DSL 代码。

## 构建

环境要求（按当前环境核对）：

| 项 | 值 |
| --- | --- |
| JDK | **17**（AGP 8.2.0 要求；本机默认 java 是 8，必须显式指定 `JAVA_HOME`） |
| Gradle | **8.2**，由 wrapper 自带，无需系统安装 |
| Android SDK | platform 34、build-tools 34.0.0、NDK 26.1.10909125 |
| AGP / Kotlin | 8.2.0 / 1.9.20 |

```sh
export JAVA_HOME=/usr/lib/jvm/java-17-openjdk-amd64
./gradlew :app:assembleDebug        # 产出 app/build/outputs/apk/debug/app-debug.apk
./gradlew :app:testDebugUnitTest    # 单元测试
```

`local.properties` 保存 `sdk.dir`，已 gitignore，**新克隆的仓库需自行创建**：
`echo "sdk.dir=$HOME/Android/Sdk" > local.properties`。

### gradle wrapper 的三个文件

`gradlew`、`gradle/wrapper/gradle-wrapper.jar`、`gradle/wrapper/gradle-wrapper.properties`
均已提交，版本对齐 Gradle 8.2。

**`distributionUrl` 指向腾讯镜像**，不是官方源：官方 `services.gradle.org` 在本机
下载中途 SSL 断开（实测），阿里镜像没有 `gradle/` 目录（404）。
换网络环境后可改回官方源，但改了要同步更新这行注释。

## 已知问题

| 项 | 说明 |
| --- | --- |
| 主题用平台 Material，不用 Material3 XML 主题 | `@style/Theme.Material3.DayNight` 来自 `com.google.android.material`（View 体系），本工程刻意不引入该依赖。启动窗口主题自定义在 `res/values/themes.xml`，parent 为 `android:Theme.Material.NoActionBar` |
| kapt 警告 `dagger.fastInit` 未被识别 | Hilt 2.48 与当前 kapt 的已知提示，不影响构建 |
| APK 大小 | 以 M4 证据中的最终文件与 SHA256 为准；release 构建启用 R8 |

## M4 界面与操作

入口为账号密码与 HTTPS 服务器地址 → 可管在线设备 → 状态。所选设备身份、路径 A / B / 离线、状态新鲜度与接收年龄常驻页首；选中设备后急停固定显示。普通控制只使用设备 `capabilities.targets` 声明的目标、命令和量程，状态陈旧、未知、离线或权限不足时禁用。

控制页按顺序显示每条命令的 ACK、RESULT 与确认依据，即使它们在同一帧到达也不会合并。`write_ack` 显示为写入确认，不声称物理动作确认；Unknown 显示“结果未知，请确认设备状态”，不自动重发。目标值与实测反馈分开，缺失值显示未知。

设置支持服务器、直连主机/端口、命令超时、状态陈旧阈值、心跳间隔/超时与连接超时。站点配置保存在 DataStore；Bearer 用 Android Keystore AES-GCM 加密；密码不持久化。Manifest 保持 allowBackup=false，Android 12+ 规则排除当前 App 全部持久化数据的云备份与设备迁移，避免恢复旧签名计数或会话。签名密钥必须是 TEE 内不可导出的 P-256 密钥并有证明链，自检失败不会降级软件密钥。公开指纹与证明可分享，导出不包含私钥、密码或票据，也不会重置命令序号。

DEBUG 构建且登录管理员后，设置中连续点击“关于”7次开启诊断工具。该独立导航页支持“签名但不发送”和公开 envelope 分享，可选“未预置测试密钥（禁止预置）”生成独立 TEE 测试签名；不会将该公钥上传或替换正式身份。Release 没有诊断入口或测试 signer。

`ExampleConsoleModule` 用 Hilt `@IntoSet` 注册中文模块，`NavHost` 对 `selectConsoleModules` 结果逐项注册与显示；新增叶模块只需自身实现和绑定，使用通用 Repository API。M1 接口、选择器与5项测试保留。

## 本机验证

在仓库根目录执行（串行运行，避免与其他工作会话同时 Gradle）：

```sh
JAVA_HOME=/usr/lib/jvm/java-17-openjdk-amd64 android/gradlew -p android --no-daemon --max-workers=2 \
  :app:testDebugUnitTest :app:assembleDebug :app:assembleRelease :app:assembleDebugAndroidTest
```

debug APK 位于 `app/build/outputs/apk/debug/app-debug.apk`；release 是 R8 缩小后的未签名 APK，正式安装仍需发布签名。编译不代表 G30 已安装或硬件链路已验收。

Compose instrumentation 使用独立渲染夹具，从真实导航入口验证状态/控制/设置/登录、能力模块进入与移除、同帧 ACK/RESULT 保留、陈旧态普通控制禁用与急停入口。它不连接实际设备、不生成软件替代签名。只可对明确指定的本地模拟器执行，禁止默认无 serial ADB 选中真实 G30。

M4 命令、原始日志、XML、APK 哈希与视觉证据见 [UI 报告](../docs/协作开发/主框架/M4-ui.md)。本机模拟器不能替代 G30 的 TEE、以太网绑定、物理屏幕密度或 M5/M6 真机验收。
