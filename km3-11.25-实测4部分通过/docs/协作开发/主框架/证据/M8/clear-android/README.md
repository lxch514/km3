# M8 Android 解除急停锁存：本地交付

本轮只做本地实现与验证，无 SSH、ADB、安装、部署或硬件动作。APK 与原始结果冻结于
`/home/zakiu/km3-artifacts/M8/clear-android/`；仓库只保留文本日志、JUnit XML 和清单。

最终命令（仓库根目录）与原始结果：

```sh
JAVA_HOME=/usr/lib/jvm/java-17-openjdk-amd64 android/gradlew -p android --offline --no-daemon --no-build-cache --max-workers=2 :app:testDebugUnitTest :app:assembleDebug :app:assembleDebugAndroidTest
# rc=0; BUILD SUCCESSFUL in 29s; 91 actionable tasks: 24 executed, 67 up-to-date
# JUnit: 192 tests, 0 failures, 0 errors, 1 existing skip (191 executed)
git diff --check -- android docs/架构设计/前端程序架构.md
# rc=0
```

192 包括既有 174 项（其中 1 项外部集成跳过）、17 项新的解除单元测试及 1 项新增
状态协议映射测试。原有 P0 会话修复的 ProxySessionRecoveryTest 4 项、AtomicSessionStoreTest
3 项全部保留并再次执行成功。新增 Compose instrumentation 1 项已随 APK 编译，**未运行**。
`test-build-notice-final.log` 为最终原始日志，`test-results/` 为最终 JUnit XML；
`manifest.json` 保存各套件计数、文件 SHA-256、命令 rc、产物和保留的会话修复文件。

初次 `compileDebugKotlin` 及紧接的首轮 test/build 均因同一个 Kotlin nullable snapshot
编译错误 rc=1；改为 `requireNotNull` 后第二轮 rc=0、190 tests/0 failures/1 skip。
补充锁存变化代次和 write_ack 不算解除反馈的边界后，最终一轮 rc=0、192 tests/0 failures/1 skip。
两个失败日志均保留，未覆盖成成功记录。最终审阅后修正旧离线提示，使其包含设备授权解除，
再次完整执行同一命令 rc=0、192 tests/0 failures/1 skip（29s），新包按本页 SHA 冻结。
前一个 0f423d 包仅作为 superseded 保留在仓库外，不用于部署。

冻结 debug APK：

- 路径：`/home/zakiu/km3-artifacts/M8/clear-android/km3-console-clear-debug.apk`
- SHA-256：`4723a8911ed2c0498e3d9987c454c9cd71c74e2b8a23f5902afc2649946e8799`
- 20,395,414 bytes；debug，未做 release 发布签名。
- `apksigner verify --print-certs` 新包与上一版 `session-fix-final` 均 rc=0，证书 SHA-256
  同为 `9e76304b1179aefc9f81ad46dc8e4be1e7d05bab93c01b4312f5597f8605612b`。
  这是与外部冻结旧 APK 的比较，不是对当前 G30 安装包的现场核验。

实现与测试边界：

- 协议白名单允许 `estop.clear`，使用九字段 JCS / DER P-256 签名，普通 COMMAND=11、优先级 3、空参数。
- 设备状态字段 22–25 原样映射。旧包缺字段时未知/不支持；supported 只表示运行时能力，密钥 capability 仍由设备核验。
- 状态页在已知锁存时醒目显示原因；仅当前设备、来源与通道 A、新鲜、已知锁存、运行时支持时出现解除按钮。
- 确认捕获 device id、boot id、原因、通道代次和已观察的锁存事实代次；同事实的周期样本不使窗口失效，任何已观察变化会失效。
- 签名前、签名后、串行队列实际写出前复核。普通历史失败拒绝解除；不走急停插队分支；A 丢失无 B/C 降级或自动重发。
- 解除独立于服务器会话；普通运动角色、授权列表等守卫保留。仅服务器会话变化不使仍有效的 A 解除准备失效，设备/路径变化与主动登出仍失效。
- 状态页可查看命令记录；ACK 不是解除确认，未知不会清横幅。正向解除结果要求 confirmed/feedback_reached；write_ack 保持 Unknown。
- 本次修改没有自动恢复运动，也不发先前动作。负向、成功、迟到结果、未知、签名中掉线、队列中换路、历史失败、取消和重复确认均有 JVM 覆盖。

现场入口文字与资源/test tags：

| 场景 | 文案 | tag |
| --- | --- | --- |
| 锁存 | 急停锁存中 | `estop-latched` |
| 打开确认 | 解除急停锁存 | `estop-clear` |
| 确认设备 | 设备 id：原始设备 id | `estop-clear-device` |
| 确认原因 | 锁存原因：原始原因 | `estop-clear-reasons` |
| 确认 | 确认解除 | `estop-clear-confirm` |
| 取消 | 取消 | `estop-clear-cancel` |

确认框标题「确认解除急停锁存」。上述 tags 均启用 `testTagsAsResourceId`。

技术风险与待验收：

1. 尚无真实屏幕截图或 Compose instrumentation 执行证据，G30 字号/滚动/弹框现场表现待主会话验证。
2. APK 编译和 JVM mock 不证明设备落盘、审计、RT 停止或真实信任密钥有 capability；须由设备和现场证据闭环。
3. App 只知道收到的锁存事实，无法察觉两个状态报告之间从未上报的解除/再次锁存；设备必须在实际执行时重新检查其权威状态。
4. 完全离线且设备墙钟未同步时，普通准入会拒绝运动与解除；是否增加本地时间源仍待用户决定。
5. 没有本轮 release 构建或生产签名；主会话应再次核对当前安装包证书后按授权升级。

清理：未建 worktree、未启动服务，无本地临时进程待清理；Gradle 输出保持忽略，冻结 APK 与原始结果按任务保留在仓库外。仓库证据无 APK、DEX、Gradle 二进制结果缓存。
