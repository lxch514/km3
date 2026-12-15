# P0-1 / P0-2 Android 本地实现记录

范围：仅 Android 源码、JVM 单测及本目录文本证据；未运行 ADB、SSH、安装、部署、force-stop、真机点击或硬件控制。保留工作树已有改动，没有提交、回退或改 shared proto。附件要求的实机验证及真实耗时仍待主会话统一执行。

## 行为

- 持久化已选设备 + 直连配置即可先建立 A；初始化顺序为配置读取 → Direct.connect → 历史/TEE 身份 → 服务器恢复。服务器会话不存在、恢复失败或 401/4001 均不拆 A。无会话可以显示状态，按钮按选择 + 可用命令通道启用；viewer 也可发签名急停。设备端仍验证授权密钥。
- 普通命令另要求当前实时验证的服务器设备授权列表包含所选设备，角色、新鲜度、能力、目标检查保留；只有 estop 不依赖角色/会话。签名前后及每次实际派发仍核对同一设备，普通命令另外核对同一有效会话。网络故障立即撤下当前服务器角色，不使用缓存 TTL 离线普通控制。
- 候选票据只用于重新验证；恢复任务唯一，1/2/4/8/16/30 秒退避并将间隔上限固定为 30 秒。每次先请求实时身份和设备列表，再发布会话和连接中转。401/4001、候选票据无效/缺失、主动登出停止恢复。主动登录、登出与设置变化递增代次并取消旧任务，迟到结果不能恢复已登出的角色。
- 主动登出新增本地持久键 `explicit_local_signed_out`：默认 false；登出 true；成功登录并验证设备列表后 false。保留已有 `selected_device`；true 时跨重启不连接 A 或恢复服务器会话。这是主动登出意图，不是缓存授权。
- P1 estop 切链/不确定写出允许使用同一 SignedCommand 对象重试，最多四次、沿用 15 秒结果窗口；不再签名，不新增序号和 command_id。仅实际尝试的通道可反馈该 ID；同一 ID 的重复 accepted ACK 不追加重复 ACK 或额外 UNKNOWN；普通命令仍不重发。全通道不可用时 FAILED + 错误色提示；如果先前尝试过，迟到结果仍可补充证据。设备端同事确认旧 ID/seq 的停止重放再次执行安全停止，highwater 仅增长。
- DEBUG Compose 点击回调采样 elapsedRealtimeNanos，包含工厂 identity() 的 TEE 自检签名、序号 DataStore 持久化、命令 TEE 签名及调度，直到 DeviceLink OutputStream.write + flush 成功。Router SENT 和 OkHttp 入队不是计量终点。最近 32 条纯内存记录，只显示 command_id 的截断 SHA256、device、channel、elapsed_ns 与结果；无 key、sig、密码、序号。失败无伪成功值。未实际测量 G30，不提供仿造的实机耗时。

## 命令与结果

工作目录 `/home/zakiu/km3/android`（等效调用方式为仓库根目录 `./android/gradlew -p android`）：

| 日志 | 命令 | rc | 结果 |
|---|---|---:|---|
| targeted-001.log | `./gradlew --offline --no-daemon :app:testDebugUnitTest --tests 'com.km3.console.data.*' --tests 'com.km3.console.router.*' --tests 'com.km3.console.ui.UiPolicyTest'` | 1 | 58 cases / 17 failed：首次旧测试预期尚未迁移；前置编辑脚本因 cwd 路径错误未应用，构建本身完成 |
| targeted-002.log | 同上 | 1 | 67 cases / 3 failed：真实连接 fixture 的时序、断链全无通道新预期、重试 UNKNOWN 末态处理待修复 |
| targeted-003.log | 同上 | 0 | 67 cases / 0 failed |
| targeted-004.log | `./gradlew --offline --no-daemon :app:testDebugUnitTest --tests 'com.km3.console.link.DeviceLinkTest' --tests 'com.km3.console.diagnostics.EmergencyStopTraceTest' --tests 'com.km3.console.router.*'` | 0 | flush 端点与有界内存/失败计量回归 |
| targeted-005.log | `./gradlew --offline --no-daemon :app:testDebugUnitTest --tests 'com.km3.console.data.*' --tests 'com.km3.console.router.*' --tests 'com.km3.console.diagnostics.EmergencyStopTraceTest' --tests 'com.km3.console.link.DeviceLinkTest' --tests 'com.km3.console.ui.UiPolicyTest'` | 0 | 包含自动恢复、登出迟到回调、无效票据停止重试 |
| targeted-006.log | `./gradlew --offline --no-daemon :app:testDebugUnitTest --tests 'com.km3.console.data.*' --tests 'com.km3.console.router.*' --tests 'com.km3.console.ui.UiPolicyTest'` | 0 | 增加空/缺失服务器授权列表与多通道重复 ACK 回归 |
| targeted-007.log | 上一行命令另加 `--tests 'com.km3.console.link.ServerLinkTest'` | 0 | HTTP 传输失败/503 也发出 ServerUnavailable，并保留候选票据 |
| full-001.log | `./gradlew --offline --no-daemon :app:testDebugUnitTest :app:assembleDebug` | 0 | 160 runtime cases / 0 failures / 0 errors / 1 skipped；历史快照，审查修正前 |
| full-002.log | `./gradlew --offline --no-daemon :app:testDebugUnitTest :app:assembleDebug` | 0 | 最终 166 runtime cases / 0 failures / 0 errors / 1 skipped；BUILD SUCCESSFUL |

唯一 skipped 是原有 `AndroidLinksIntegrationTest.realM3HttpsWssLifecycle`（外部真实服务集成），没有将其当作本轮已执行。各类 totals 在 `junit-totals.json`，最终原始 JUnit XML 已保留；历史 full-001 totals 和 160 个运行时身份另存 `full-001-junit-totals.json` / `full-001-test-case-ids.json`。最终没有遗漏 full-001 的任何用例身份。

## 原有用例与断言迁移

`source-before.json` 是编辑前 Kotlin 文件 SHA256 快照。18 个修改过的既有 Kotlin 文件均与 M6 `g30-upgrade063/frozen-source81` 内容完全匹配，审计使用该已存在基线，未重建伪“修改前源码”。后来才编辑的 LocalStoreTest、DeviceLinkTest、CommandRouterServerStateTest、ServerLinkTest 原始完整副本在产物目录 `test-source-before/`。

frozen-source81 有 136 个 @Test 方法，当前 158 个；原有方法全部保留，无重命名。参数化运行基线 144 → 当前 166；增加 22 个运行时用例。`test-case-audit.json` 列出每个新增方法；`source-change-audit.json` 保留 SHA 和逐文件静态断言调用数。没有减少任何文件的断言调用数：

| 文件 | 原有/当前用例 | 原有/当前 assert*/fail 调用 |
|---|---|---|
| RepositoryTest | 6 / 6 | 40 / 40 |
| SessionRestoreTest | 16 / 16 | 88 / 94 |
| UiPolicyTest | 8 / 8 | 29 / 34 |
| CommandRouterTest | 12 / 12 | 51 / 51 |
| CommandRouterServerStateTest | 10 / 10 | 52 / 52 |
| LocalStoreTest | 3 / 3 | 12 / 14 |
| DeviceLinkTest | 4 / 5 | 16 / 23 |
| ServerLinkTest | 7 / 8 | 31 / 34 |

授权改变的旧预期逐项说明：

1. UiPolicy 的无通道急停原为 true，改为 false；viewer 原为 false，改为 true。保留原方法，增加无会话可急停、无会话普通控制 false。
2. RepositoryTest 的 viewer 急停拒绝改成普通命令拒绝，并实际发送 viewer 急停；原“没有发送”断言改为“已发命令全是 estop”，后续计数相应增加。401 不再把仍有 A 的急停在途命令改 UNKNOWN；其 SENT 证据保持。
3. SessionRestoreTest 的无会话 helper 保留 session/devices/capabilities 和 server 检查；direct connect 的零调用预期改为“持久化选择且非主动登出时一次”，并实际发送 estop、拒绝普通命令。viewer、origin 变化、expired/corrupt bundle、503 等仍不得获取普通控制或导出。有效服务器授权列表明确移除设备时，也保留本地选择、直连和状态，仅拒绝普通控制；旧 removedDeviceSelection 方法名保留，但两个 assertNull 改为本地选择不变的 assertEquals，断链 assertFalse 改为仍连接的 assertTrue，增加实际急停和普通命令拒绝。冷启动/自动恢复/刷新/签名期间移除授权的四个新增回归独立覆盖该边界。主动登出重启继续 zero connect。
4. RouterServerStateTest 的“全命令通道断开”前两处 UNKNOWN 变为 FAILED（P0-2 明确要求）；迟到 ACK 仍 UNKNOWN，迟到 confirmed 仍确认；所有旧断言保留，方法名保留以便审计。
5. FakeTransport 默认 false，connect 根据配置/设备实际置 connected；单测 Router 需要在线的既有 fixture 显式 true，Repository 依靠 initialize 的实际 connect。Repository statusAging 测试在连接投影完成后再发送状态，随后仍验证签名期间状态老化阻止普通命令。

静态计数证明没有净减少调用，不能单独证明语义保留；以上预期迁移、基线内容和新增普通守卫断言一起供主会话独立评审。

## APK 与下一步

产物：`/home/zakiu/km3-artifacts/M7/android/km3-console-p0-debug.apk`，保持 DEBUG（0.1.0 / versionCode 1）。

- SHA256：`4cc3f14edde6dacfec25f2a652aa4927df561625151de4a529e70548381aadea`
- 签名证书 SHA256：`9e76304b1179aefc9f81ad46dc8e4be1e7d05bab93c01b4312f5597f8605612b`
- 构建目录原件与外置产物 SHA256 一致，见 `APK-SHA256SUMS.txt`。
- 证书原始核对输出见 `apk-certificate.txt`；尚未与实机已安装证书核对，因此本记录不授权或声称已升级。

精确变更清单为 `changed-files.txt`，最终源 SHA256 为 `source-final-SHA256SUMS.txt`。历史 full-001 / full-002 APK 为 `km3-console-p0-debug-full001.apk` / `km3-console-p0-debug-full002.apk`，供复核前一轮快照；部署只使用上面的最终 APK。无新增依赖，无 APK/ELF/tar 写入证据目录；本目录只含文本日志/清单/XML。构建缓存按工程惯例保留。临时测试目录由各 JVM 用例回收，原始测试源码副本和 APK 为有意保留交付物。

待主会话：独立审查、三端完整矩阵、签名匹配后唯一计划内覆盖升级、受控断服后进程内会话恢复、与 P0-4 合并的一次 mock 急停及真实点击→flush 时间。离线普通控制 TTL 与网络解除急停仍是待用户决定设计项，不在本轮实现。

## 最终补充：离线导航仪器测试源码同步（仅编译）

独立审查后，仅追加修改 `android/app/src/androidTest/java/com/km3/console/ui/ConsoleNavigationTest.kt`：原有两处 session=null 后立即断言登录页，调整为先断言离线提示、急停可用、普通控制禁用/入口隐藏、能力页隐藏，再显式点击 `nav-login`，保留原来的登录页断言。原有四个方法名称及其 37 个断言调用全部保留，当前五个方法、62 个断言调用；增加 `persistedDeviceWithoutSessionKeepsOfflineStatusSettingsAndExplicitLogin`，覆盖启动进入状态页、急停仅调用 fixture、设置/登录/状态入口可达、模块不渲染。

修改前实际完整源码已先保存为 `/home/zakiu/km3-artifacts/M7/android/test-source-before/ConsoleNavigationTest.kt`，SHA256 `82aff7f2f367122d0fe72e3b012f5be7ff6778130280091a644ae3b951eec30f`，与 M6 frozen-source81 完全一致。修改后 SHA256 `e6ab0d0088386115c1d5aad2bde19c52490ad01ac2a14463dd258dee7a860716`。详见 `navigation-source-before.json`、`navigation-compile-audit.json`、`navigation-case-audit.json`。

仅执行 `./gradlew --offline --no-daemon :app:assembleDebugAndroidTest`，rc=0，日志 `android-test-compile-001.log` 为 BUILD SUCCESSFUL。**未执行任何仪器测试**，未安装测试 APK，未使用 ADB，也未重跑 M6 实机用例；本项编译结果不增加前述 JVM 已执行用例数，JVM 仍为 full-002 的 166/0 failures/0 errors/1 skipped。

主代码和 JVM 测试均未修改：`main-jvm-approved-25-SHA256SUMS.txt` 保留独立审查批准的原 25 个文件，逐项重核 rc=0（`main-jvm-approved-25-recheck.log`）。主 APK 构建目录原件和外置产物均仍为 SHA256 `27bb04dc016bf2d3e17e0a123bd4686da59d987c9d549f196c0c1e710422a96c`。最终 `changed-files.txt` / `source-final-SHA256SUMS.txt` 现包含这一个 androidTest 文件，共 26 个文件，19 个修改过的既有 Kotlin 文件的修改前 SHA 均匹配 frozen-source81；该补充不改变既有主 APK 部署冻结值。


## 测量交付补充：固定 DEBUG 日志标签（最终部署冻结）

仅在 `AppEmergencyStopTrace.process` 为 DEBUG 进程配置 Android Log 输出，固定 tag `KM3_ESTOP_TRACE`。普通 `EmergencyStopTrace` 默认 sink 为 no-op，可在 JVM 注入测试回调，不调用 Android Log。生产 sink 只输出实际 DIRECT 写出尝试，每次尝试至多一行；签名/派发前失败继续保留于内存诊断，不输出伪 DIRECT 结果。内存环上限仍为 32 条。

固定事件格式（以下是格式，不是实机输出）：

```text
command_hash=<16 lowercase hex|null> device_hash=<16 lowercase hex|null> channel=DIRECT elapsed_ns=<nonnegative integer|null> result=<write_flush_success|write_failed>
```

原始设备文本与 command_id 先转为截断 SHA256，字段名和 channel/result 值均按固定白名单生成；不存在 key、sig、envelope、密码、token、command_seq 或原始异常字段。写出耗时在生成日志文本、设备 hash 及调用日志之前已经从单调时钟采集；日志 sink 异常被捕获，DeviceLink 的成功/失败诊断调用也由 best-effort 包裹，不改变真实发送结果。设备写出失败使用 null，不能当作零耗时成功。

计量起点是 **App Compose onClick 回调开始**，终点是本机 `OutputStream.write + flush` 成功后的单调时间；包含两次 TEE 签名、一次持久化与调度。它**排除物理触屏到 App 回调的输入延迟，不是设备接收时间，也不证明设备已停止**。此次未做任何实机点击或采集，因此真实 G30 时间仍待主会话完成一次已授权 mock 急停。

主会话可在该唯一一次点击后仅对标签定向读取，免于再次点击急停或依赖诊断页入口（本 worker 没有执行下面命令）：

```sh
adb -s <G30-adb> logcat -d -v raw KM3_ESTOP_TRACE:I '*:S'
```

验证记录：

- `log-sink-targeted-001.log`：`./gradlew --offline --no-daemon :app:testDebugUnitTest --tests 'com.km3.console.diagnostics.EmergencyStopTraceTest' --tests 'com.km3.console.link.DeviceLinkTest'`，rc=0；8 个用例。新增固定格式/字段注入/隐私与 throwing sink 测试；既有真实流 flush-gate 测试改用 throwing sink，仍验证成功 send 不被日志异常改成失败，流失败仍失败且 elapsed=null。
- `full-003.log`：`./gradlew --offline --no-daemon :app:testDebugUnitTest :app:assembleDebug`，rc=0；**167 runtime cases / 0 failures / 0 errors / 1 同一既有外部集成 skipped**。源方法 136→159，未遗漏 full-002 的任何运行时身份。未执行仪器测试，导航 fixture 仍为此前编译的五个源码用例，SHA 不变。
- 最终主 APK SHA256：`4cc3f14edde6dacfec25f2a652aa4927df561625151de4a529e70548381aadea`。调试签名证书 SHA256 仍为 `9e76304b1179aefc9f81ad46dc8e4be1e7d05bab93c01b4312f5597f8605612b`；外置产物与构建目录原件一致。先前批准的 27bb APK 仅作为 `km3-console-p0-debug-full002.apk` 历史保留，不作为此次部署产物。
- `approved-26-before-log-sink-SHA256SUMS.txt` 保存本次改动前冻结值；`log-sink-scope-audit.json` 确认只修改 EmergencyStopTrace、DeviceLink 两个主文件、两个对应 JVM 测试及 README 说明，其余 21 个已批准文件 SHA 不变，导航 fixture SHA 仍为 `e6ab0d...`。最终总清单仍为 26 个文件，`source-final-check.log` 重核 rc=0。

此次没有更改 release/role/运行时控制守卫，没有新增依赖、协议字段或采集编号链；没有 ADB、安装、logcat 实际读取或其他设备操作。后续无额外主代码改动计划。
