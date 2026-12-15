# M4 Android 两条链路与协议适配

本子任务仅修改 `android/.../link/`、对应 JVM 测试、独立宿主互通 runner 和本报告/证据；没有提交、远程连接、ADB、SSH、部署或真实执行器帧。数据模型、签名/持久化/Repository/Router 与 UI/Gradle/Manifest 分别由对应 owner 交付。

## 传输与协议

DeviceLink 通过 `ConnectivityManager.requestNetwork(TRANSPORT_ETHERNET)` 申请以太网，用选中的 `Network.socketFactory.createSocket()` 连接配置地址；没有进程级路由绑定，也没有 Wi-Fi 回退。丢失选中 Network 或断开时关闭 socket、注销 callback。只有收到设备标识匹配、protocol_version=1.0、dictionary_version=1、schema_version=1/2 的 STATUS_REPORT 才发布可用直连；TCP 建连和心跳不产生虚构状态样本。Android `CHANGE_NETWORK_STATE` 由 UI owner 补齐。

路径 A 保留 10 字节帧头、CRC 和原八例测试；payload 使用完整 protobuf Message。外部类型、Message.type 和 oneof 不符即断开，长度、CRC、截断及零进度读均拒绝。已签字段逐项从 immutable SignedCommand 映射；内层原始 ts、参数字符串、sig DER 的 base64 包装和 key_id 不归一化。uint64 使用 `toULong()/toLong()` 位转换，字符串始终精确保留，包括超过 2^53 和 uint64max。

状态在 A/B 两条路径进入同一 snapshot 适配器；B 使用 M2 `preserve_proto_field_names` 的 snake_case、CMD_* / VALIDITY_* 枚举及 uint64 JSON 字符串。保留能力范围原字符串、结构化能力/目标状态、boot/seq/源单调时间/validity/valid_fields、原始 payload 和 Android 到达单调时间。只有 valid_fields 明确列出的聚合值和 target/measured 字段进入显示值；measured 不由 target 合成，缺失 quality 不显示为零。

ServerLink 使用原生 OkHttp HTTPS REST/WSS，默认平台证书验证和 hostname verifier；运行时地址只接受 HTTPS 根路径或 `/api/v1`，没有 trust-all、明文生产开关或 JWT。统一 HTTP `{success,data,error,ts}` 解析登录 `data.token`、用户与 `data.devices`，票据由数据 owner 的 TicketStore 加密保存。公钥只上传不可信副本；logout、401 和 WS 4001 清除票据并通知 Repository。

服务器订阅 `device/<id>/status`，解析 `{topic,device_id,data:<原状态>}`。完整原签名 envelope 字符串直接用于 command/estop，不经重新序列化。`command_state` 保留 pending/queued/sent/acked/completed/failed/timeout/cancelled、完整 F6 RESULT 与已知时间；queued 不伪造设备 ACK。acked 的 ACKED timeline 由 Router owner 映射，failed+unknown 的执行结果仍为 Unknown。

急停绕过普通队列：A 直接争取当前帧写锁，B 使用独立且同样 Bearer 认证的优先 WSS socket。A 不能截断进行中的帧后继续使用流；配置的 `connectTimeoutMs` 同时限制一次 TCP connect/write，独立 Default dispatcher watchdog 在写入预算耗尽时关闭该次确切连接，解除阻塞并发布断线。普通队列有界，队列帧绑定连接身份，过期连接的待发帧不会落到新连接。两条路径只恢复心跳/订阅，不自动重发命令。心跳 5s/30s 默认值走 SiteSettings；断线、取消、心跳超时均关闭实际 socket 解除 IO。

## 验证证据

UI owner 统一串行执行 Gradle；本子任务没有并发调用 Gradle。早期完整日志与精确 argv/rc 保存在 `证据/M4/ui/gradle-001.*`、`gradle-002.*`。第二轮 rc0，原 frame 八例、新协议十例、DeviceLink 三例、ServerLink 六例均零失败；全工程当轮 58 例、三个 APK task 成功。随后按独立审查补充写入超时、B ACK timeline、源样本年龄、真实互通等验证，第二轮不能代替最终源码验收。

独立互通入口 `tools/testing/verify_android_links.py` 使用冻结 M3 none binary（SHA256 `6a73d0997210040bc4a6d275c33c5f53eced7159d76be86cb25822a011f52193`）、原生本机 PostgreSQL16 独立 schema、TLS1.3 localhost proxy 和内存 Ed25519 假设备。JVM 用临时 CA trust store 注入**仅测试** OkHttpClient，保留默认 hostname verifier；临时 JCA P-256 主机 fixture 签名由 Python cryptography 独立验证。它覆盖真实 HTTPS 登录/列表/公钥、WSS 状态/ACK→RESULT/P1、断连恢复订阅而不重发、数据库吊销导致 4001。fixture_wait 仅是假设备扣留 RESULT 的测试参数，不是 M2 驱动参数。该 fixture 不替代已独立验证的 M2 验签或 G30 TEE。

首轮真实互通 [interop-001](证据/M4/links/interop-001/) 的链路 31 例全部实际执行且零失败/零跳过（frame8 + protocol11 + DeviceLink4 + ServerLink7 + 真实 HTTPS/WSS1），包括阻塞写入 watchdog 和真实 M3 生命周期。完整统一 Gradle 最终 rc1：lint 发现 Keystore API31 调用、theme API27 属性和 CAMERA uses-feature 三项错误，均位于其他 owner 范围；原始完整失败保留于 `gradle.log`，对应精确 argv/rc 为 `gradle.command.json`。该轮 runner 在 Gradle rc 断言处终止，没有将后续整体 runner 检查冒充成功；真实链路成功只依据其当轮 XML/原始 stdout。临时 schema/目录清理收据为 complete。随后 UI/Data owner 修复 lint，并补上 fixture 环境下 Test task 必须实际执行、禁用任务缓存的重现性规则。

第二轮 [interop-002](证据/M4/links/interop-002/) 保留了真实互通等待 STATUS 超时失败；其余 JVM 单测通过，整体 rc1，清理 complete。原因是宿主 `WsClient.receive(timeout=.1)` 自动回复 heartbeat 后可用 `TimeoutError` 表示短轮询耗尽，而 runner 只捕获 `queue.Empty`，导致假设备后台 worker 退出。`interop-observations.json` 明确记录 `worker_errors=[TimeoutError]`、零命令、TLS1.3 三次、未执行吊销；修复为同时捕获两种正常轮询结束，不增加等待超时。

独立源码复核还发现 Android 到达时钟应与 Repository 同为 `SystemClock.elapsedRealtime`，原 `System.nanoTime` 在深睡后属于不同计时域。生产两条链路现在默认注入 `AndroidConsoleClock`；JVM 显式注入纯 JVM clock，两条链路测试均断言指定的到达时刻 4242 原样保留。该修复与第二轮启动通知存在交叉，第二轮不能作为最后源码冻结证据；第三轮前明确冻结 14 个输入于 [source-freeze-v1.json](证据/ARCHIVE-INDEX.md#entry-29102b11721bd6eb8e83)，manifest SHA256 `4a58fd0f3cf225169a562e098b91a607ead83021a0f728bc8d8e1fc10dd35022`，后续正式验证须先核对 hash。

第三轮真实互通已恢复，31 个链路测试零失败/零跳过，3 条命令各发一次，TLS1.3 五次握手并执行真实会话吊销；整体 rc1 只因 UI backup extraction XML 的八项 lint 错误。第四轮 rc0，但 UI owner 随后撤回其中 backup 兼容候选并修为最终版本；两轮原始日志和清理收据均保留。它们不替代第五轮最终输入的验收。

最终权威轮次为 [interop-005](证据/M4/links/interop-005/)，[汇总](证据/M4/links/final-summary.json) 复核源码 14/14 无漂移、JVM 74/74、零失败/零跳过；其中本链路五个 suite 共 31/31，保留原 frame8，新增 23。runner 11 个外部检查全部成功；真实设备 fixture 独立验证三条 P-256 签名，normal/P1/inflight 三个不同 command_id 各收到一次，重连不重发；实际 TLS1.3 五次握手，真实 PostgreSQL 吊销产生 4001 并清票据。完整原始输出、每 suite XML、观察记录与清理收据均位于该轮目录。

精确 Gradle argv 为 `/home/zakiu/km3/android/gradlew --no-daemon --console=plain --max-workers=2 :app:testDebugUnitTest :app:assembleDebug :app:assembleRelease :app:assembleDebugAndroidTest :app:lintDebug`，cwd 为 `/home/zakiu/km3/android`，由 runner 设置私有 fixture 配置路径环境变量，退出码 0。三个 APK task 和 debug lint 成功；lint 为 0 errors / 5 warnings，未隐藏告警。`gradle.command.json` 保存 argv、rc 与运行时间，`gradle.log` 保存完整输出。独立 Python syntax 与 scoped diff check 同为 rc0，原始命令及日志也保留。

## 边界与清理

宿主 JVM/Fake IO 不能证明 Android Ethernet NetworkCallback 在 G30 上的行为、Keystore TEE、真实网络路由、真实板子或物理执行。正式三端部署、G30 上 1Hz/拔插光纤/授权公钥以及硬件验收仍属于 M5/M6。

runner 只关闭自己创建的本机进程/套接字，删除自己的随机 PG schema 和精确临时目录；完整日志/测试 XML/源码 hash 作为证据保留。五次真实互通的 cleanup 均 complete，逐一复查临时目录均不存在，见 `final-summary.json`。主机 fixture 私钥只在各自进程内存或已删除的临时 TLS 目录，票据只在 JVM fixture 内存；公开日志不含登录口令。Python syntax check 生成的本 runner pyc 已删除；源、正式构建产物和验收证据保留，未删除其他 owner 产物。
