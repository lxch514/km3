隔离副本已完成回归复现、最小客户端修复和离线构建。当前工程没有应用补丁。

- 隔离目录：`/tmp/km3-estop-ui-fix001-_72yp1lo`。
- 只改隔离副本 `android/app/src/main/java/com/km3/console/router/CommandRouter.kt`，新增同包 `CommandRouterServerStateTest.kt`。服务器、协议解码、签名策略和现有测试文件均未改。
- 原始清单：`/tmp/km3-header-age-_vtk912v/inputs.json`，SHA-256 `8584162e96ea0a6a246a314fc6c345d739faa538b7dde625934e2cf9b538df1a`。77 项是 76 个普通文件加 1 个 proto 链接；与 Android versionCode 无关，versionCode 保持 1。
- 修改前隔离输入逐项等同原清单；修改后清单记录路由及新增测试；构建后再次核对。最终当前工程 77 项输入与两个当前工作区 APK 的哈希均未变化，见 `boundary-check-after.json`。

修复优先处理 `acked`，按状态记录真实 ACK；`pending/queued/sent` 中的嵌入结果不进入执行结果处理。只有合法终态 `completed/failed/timeout/cancelled` 可以消费嵌入结果。真实 Unknown、无效 completion_basis、15 秒超时、通道切换后的 Unknown、迟到确认和终态去重继续使用原规则。没有重发机制改动。

测试采用生产 LinkProtocol JSON 解码和纯 JVM fake transport，复现服务器源码所构造的占位结果。关键序列是 pending + unknown/unconfirmed 占位结果 → acked + 同占位结果 → completed + confirmed/feedback_reached；修复后 ACK 保留且中途没有伪执行结果。另覆盖所有非终态携带 unknown/confirmed、错误通道、真实终态 unknown/failed、无效完成依据、拒绝状态、断线/超时后的 ACK 和迟到确认，以及两个通道的终态乱序/重复事件与恰好一次急停发送。

| 检查 | rc | JUnit 原始统计 |
| --- | --- | --- |
| 原始完整基线 `:app:testDebugUnitTest` | 0 | tests=111, failures=0, errors=0, skipped=1；实际执行110 |
| 原始路由 + 新回归类（red） | 1 | tests=10, failures=6, errors=0, skipped=0 |
| 修复路由 + 相同回归类（green） | 0 | tests=10, failures=0, errors=0, skipped=0 |
| 修复后完整套件 | 0 | tests=121, failures=0, errors=0, skipped=1；实际执行120 |
| `:app:assembleDebug :app:assembleDebugAndroidTest` | 0 | 编译/打包成功，未安装、未执行 instrumentation |
| 纯隔离树内 `git apply --check` 及应用后逐字节比较 | 0 | 补丁结果与已测试源码相同 |

完整套件的原有 111 个用例身份和结果逐项保留，原测试源码输入也未变化。跳过项为 `AndroidLinksIntegrationTest.realM3HttpsWssLifecycle`，没有设置 KM3_ANDROID_LINK_FIXTURE。构建均使用 `--offline --no-daemon --no-build-cache` 和独立 Gradle/JVM/Android 用户目录；仅复制公开依赖缓存，未复制用户私钥或账户配置。实际命令、环境、rc、耗时及日志 SHA 在每个 `*-command.json`，JUnit 原始 XML 保留于对应 `*-xml/`。

最初三个环境失败也保留：`baseline-jvm` 无法定位隔离 debug keystore；`baseline-jvm-retry` 和 `baseline-jvm-diagnostic` 证明 ANDROID_USER_HOME 与 ANDROID_PREFS_ROOT 同时设置发生路径冲突。删除后者并创建隔离目录后完整基线成功。没有改项目构建文件来绕过问题。

隔离 APK 仅作编译证据：

| 文件 | SHA-256 |
| --- | --- |
| `/tmp/km3-estop-ui-fix001-_72yp1lo/android/app/build/outputs/apk/debug/app-debug.apk` | `9ac4818fa7a404356c776102492cc3082a92f04e37cc749b9495df6e67596c36` |
| `/tmp/km3-estop-ui-fix001-_72yp1lo/android/app/build/outputs/apk/androidTest/debug/app-debug-androidTest.apk` | `55bc342c76cd42b7c0f5f89d92c98cbd6f3498c00ed0817949986df0df6e087a` |

两个隔离 APK 的公开证书 SHA-256 为 `9e5c953aed6141806e5b157ac540994774e861c8033cee0934132d113f9aea1f`。本地冻结已安装参考对 f3059b38… / 844c38e0… 的文件哈希与公开证书已只读验证，其证书为 `9e76304b1179aefc9f81ad46dc8e4be1e7d05bab93c01b4312f5597f8605612b`，因此隔离 APK 不具备原应用的原地升级资格。当前工作区 build 输出 2aa11e9f… / e2d279ec… 与该冻结已安装参考对是不同 APK 字节；分别记录，未混同。没有读取或复制旧 debug key，更没有接触 G30 正式硬件密钥。

可审查补丁为 `production.patch`、`regression-tests.patch`、`combined.patch`，使用真实仓库相对路径。combined SHA-256 为 `2f189eb55325f3a230eb2801fa8f999f00c71d486936ebe651620479e520497b`。原路由 SHA 为 `f9ca2185bd88426356b271eca098672d95b49ee901da0e6954a6e14964b17544`；修复路由 SHA 为 `3f9e03150cfb0805cba183f02bf6ebff41a35b0f45ef9f4ced9bcb4d34b497a3`。

边界：本交付证明源码缺陷可复现及该输入序列的修复；未捕获原现场实际 WebSocket 输入，不能据此断言现场唯一根因，也未建立后来真实结果丢失。没有 ADB、SSH、网络夹具、部署、实机控制、G30 命令签名、正式密钥/策略读取或 harness 访问。当前 Android 源码保持冻结，等待根会话独立 B4 验收和后续集成。

清理：本次构建无遗留的隔离 Java 构建进程；为根会话复核而保留隔离目录、公开依赖缓存、构建产物和仅在隔离目录中的新 debug key。没有删除其他人的临时目录或工作区文件。APK 与 key 不复制到此文档目录。
