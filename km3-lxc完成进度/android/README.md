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

## 修订记录 2026-11-09：P0 离线直连与急停

- 本地已保存 `selected_device` 与直连设置时，初始化先建立路径 A，再处理历史、TEE 身份和服务器恢复。未完成服务器身份与设备列表实时验证前，仅显示状态和发送签名急停，界面显示「服务器不可用：仅直连状态与急停」。普通命令要求当前实时验证的服务器设备授权列表仍包含所选设备，并保留角色、新鲜度、能力、目标和历史存储检查。即使服务器返回空列表或移除设备，本地选择、A、状态和急停仍保留。
- 401/4001 清除候选票据、撤下普通控制权限并断开中转，直连不受影响。网络故障也撤下普通控制权限，但保留候选票据；单一后台任务以 1、2、4、8、16、30 秒（随后每次最多 30 秒）的退避重试实时验证，服务器恢复后自动恢复会话及中转。候选票据不授予任何离线普通控制权限。
- 主动登出同时断开直连/中转，新增本地持久键 `explicit_local_signed_out` 记录该意图，保留 `selected_device`。该标记默认 false（兼容既有安装），登出置 true，成功登录并验证设备列表后置 false。重启时 true 会阻止直连和会话恢复；恢复任务用代次检查和取消防止迟到回调恢复已登出的会话。
- 仅 P1 `estop` 可在通道变化或不确定写出后重试，同一点击复用原签名命令，最多四次写出，窗口不超过既有 15 秒结果等待期。ACK/RESULT 只接受实际尝试过的通道，同一 ID 的重复 accepted ACK 不重复入账；普通命令仍不重发。所有通道不可用时显示醒目失败提示，已有尝试的迟到结果仍可补充真实证据。重试不新增签名、command_id、command_seq 或协议字段。
- DEBUG 诊断页新增「急停按下到路径 A 写出」公开测量。起点为 Compose 按钮回调中的 `elapsedRealtimeNanos()`，终点为 `DeviceLink` 的 `OutputStream.write` 和 `flush` 成功；包含两次 TEE 签名、一次序号持久化与调度。内存只保留最近 32 条记录及关联，不持久化密钥、签名、密码或序号。中转入队与 Router SENT 不作为写出成功，失败没有伪造耗时；该指标不证明设备已执行停止。
- 本地验证：`./gradlew --offline --no-daemon :app:testDebugUnitTest :app:assembleDebug`，167 个运行时用例、0 failure、0 error、1 个既有外部集成跳过。新 APK 保持 DEBUG。实机安装、旧包签名核对、断服恢复和一次 mock 急停测量由主会话统一执行，本段不是实机验收记录。

DEBUG 急停测量另有固定日志标签 `KM3_ESTOP_TRACE`，只有生产进程的 `AppEmergencyStopTrace.process` 输出，每个实际直连写出尝试最多一行：

```text
command_hash=<16位小写十六进制|null> device_hash=<16位小写十六进制|null> channel=DIRECT elapsed_ns=<非负整数|null> result=<write_flush_success|write_failed>
```

字段值不含原始设备文本、command_id、密钥、签名、票据、密码、序号或异常文本。成功 duration 在调用日志前取得，日志异常不会改变发送结果；签名前/派发前失败继续显示在内存诊断中，不伪装成 DIRECT 写出。此指标起点是 App 的 Compose onClick 回调，**不包含物理触屏到回调的系统输入延迟，也不是设备接收时间**。单次授权急停后可由主会话只读取该标签，免于再次点击急停或进入诊断页；本地实现记录不表示已执行实机日志采集。

## M8：路径 A 解除急停锁存（2026-11-10）

状态页以设备报告显示「急停锁存中」和原因。所选设备在路径 A、状态新鲜、已知锁存且
报告支持解除时，显示「解除急停锁存」。二次确认固定显示设备 id 与锁存原因，取消不发送；
确认时再次核对设备、启动标识、原因、锁存和通道代次，失效后需重新确认。

`estop.clear` 独立于服务器会话，设备预置信任密钥必须有 `estop.clear` capability。
M8 离线提示为「服务器不可用：仅直连状态、急停与设备授权解除」。
它使用普通签名 COMMAND、优先级 3、普通队列及历史检查；仅路径 A，掉线不降级、不重试，
解除后不会恢复先前动作。设备仍执行普通命令的时间、序号、防重放等所有守卫。
未同步墙钟时可能拒绝解除。状态页命令记录保留 ACK、RESULT、失败与 Unknown，
不会把 ACK 或本地发送当作解锁成功。旧设备缺少新增状态字段时显示未知并隐藏解除入口。

本地证据见 [M8 Android 解除锁存证据](../docs/协作开发/主框架/证据/M8/clear-android/README.md)。
本地编译、单元测试与 instrumentation APK 编译不构成 G30 安装或设备执行验收。
