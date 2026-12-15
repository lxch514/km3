# M4 Android 状态、安全与命令路由

本子任务实现 `data/`、`security/`、`router/`，提供给链路和 UI owner 的共享接口先行发布并已集成。未改 M1 `CommandSecurity.kt`、原安全测试、跨语言向量、原帧断言。无 commit、push、sudo、远端、ADB 或真实执行器操作；未访问 `harness/`。

## 已实现行为

- `ConsoleContracts.kt` 冻结 `ConsoleRepository`、`CommandTransport`、`ServerGateway`、`TicketStore`；签名字段、完整封装及 RESULT 原文/执行状态/完成依据保留。能力与目标状态为通用 DTO，增加模块或驱动不要求修改 Repository 公共接口。
- `CommandFactory` 采用 M1 JCS/P-256/SHA-256/DER/base64/SPKI key_id。原始 `ts` 不被转发改写；参数值始终为字符串。command_id 使用带全部 48 位时间戳的单调 UUIDv7，外层传输 id 独立使用 UUIDv4。
- 每个 key_id 的 uint64 序号用十进制字符串及 BigInteger 处理，通过 DataStore 原子 edit **完成落盘后**才能签名/发送。超过 2^53、uint64max、并发分配及进程重开均不经过浮点或有符号 Long。计数缺失、损坏、耗尽均拒绝发送；不会自动归零。新密钥注册与已有密钥读取分别处理。
- Bearer 仅以 Android Keystore AES-GCM 密文写入 DataStore；密文含版本和随机 IV，并使用 AAD。密码不保存、不记录，调用结束清空 CharArray。站点 URL、主机、端口、所选设备和时序参数持久化；物理现场值默认空，不在 Kotlin 写入现场地址。
- `AndroidKeystoreSigner` 显式生成 secp256r1 密钥并申请证明链，要求精确 `TRUSTED_ENVIRONMENT`、不可导出的私钥及本机签名验签自检。没有软件备用实现。Keystore、签名、证明、AES 操作在 `Dispatchers.IO`；公开 Ed25519 临时别名探测 API 仅供后续显式真机调用。
- 主要密钥公开 SPKI、指纹和证明链供人工核对；服务器副本不是设备授权。仅签名导出 API 不进入任何发送路径。DEBUG 未预置测试别名独立生成 TEE 密钥和独立序号，不替换主要指纹，不上传为可信密钥。应用内没有私钥导出 API；JVM fixtureSigner 只存在于测试源码。
- 路由仅在 A ready 时取直连权威，否则 B，离线立即如实失败。普通发送等待与 P1 分开，P1 绕过普通队列但仍需角色、签名、持久序号。预签名/排队工作带 authority epoch，设备或通道变化后不转送到新通道。
- 15 秒没有 RESULT、通道变化或会话撤销时，在途命令追加 **「结果未知，请确认设备状态」**。ACK 与 RESULT 保存在不可变有序 timeline，同一帧内连续到达也不丢 ACK；中转 queued 不伪装 ACK，acked 来自真实 ACK。迟到 ACK（包括拒绝）保留证据并维持 Unknown，迟到有效 RESULT 可解决临时 Unknown。
- 只有 success=true、execution_state=confirmed 且 completion_basis 为 write_ack/feedback_reached 才确认成功。矛盾或缺失完成依据保持 Unknown，保留原始 RESULT，不改写设备消息。
- 普通控制在实际发送前重新检查 operator/admin/superadmin 角色、会话、设备、当前状态新鲜度、声明能力及指定目标可用性；ESTOP 保持角色/签名检查但不依赖新鲜度或普通能力。
- 新鲜度要求 boot_id、正序号、已核定正 max_age、有效性与源时钟元数据；未知字段不补 0。设备同一报告时钟域内的 `received_mono_us - sample_mono_us` 使用 BigInteger 计算，再加 Android 到达后的单调经过时间，绝不直接比较设备和 Android 单调钟。旧序号与已退休 boot 的晚到样本不刷新状态；设备切换清空快照与能力。
- Room 追加保存完整时间线证据。普通发送之前先写持久记录；P1 跳过可选 Room 历史前置等待，通过独立后台观察器保存历史，不影响其必须完成的签名序号持久化；重启读取历史，原 Pending/Sent/Acked 追加 Unknown，既有 Confirmed/Failed 保留，且不重发。持久化失败会公开提示并停用普通控制，急停仍可用；结果收集器不会因单次保存失败静默死亡。

## 本地验证

统一 Gradle 由 UI owner 串行运行，避免多个 daemon/生成任务竞争。首次编译时本子任务 14 项测试为零失败；后续补上复查回归。最新 JVM XML 为 **27 项本子任务测试，零失败/错误**：Router 12、Repository 6、History 3、LocalStore 3、CommandFactory 3。interop-002 对本子任务 27 项测试及原安全 4 项均为零失败/错误；该轮统一 JVM 共 74 项，其中链路 owner 的 `realM3HttpsWssLifecycle` 1 项超时，属于待诊断重试，不能据此宣称整体验收完成。统一完整 argv/rc、APK 与 lint 结论以统一 runner 原始证据为准，后续重试追加。

测试包括真实 DataStore 文件关闭/重开、并发序号分配、uint64 边界及损坏拒绝；ACK→RESULT 同 tick、真实 B JSON sent→acked→completed、排队/签名期间切换与新鲜度改变、P1 旁路、离线与撤销、迟到 ACK/RESULT、F6 矛盾结果；历史编解码/重启投影与保存失败；UUIDv7 时间戳与时钟回退。历史 Repository 测试使用内存 DAO seam，不冒称 SQLite 真机重启实测。

失败记录保留：interop-001 JVM 73 项零失败、三个 APK 编译完成，但 `:app:lintDebug` 返回整体 rc=1，含本子任务 KeyInfo.securityLevel 的 NewApi 检查及 UI owner 的两项错误。`check(SDK>=31)` 对 lint 不构成可识别的 API guard，已改为显式 `if (SDK<31) error(...)`，没有降低 TEE 要求。随后修正 P1 不等待可选历史写入，补锁存回归，统一复跑结果另见最终封存索引。

M1 安全主源码、原安全测试、唯一向量三项的 SHA-256 与 M1 manifest 逐项一致。限定路径 `git diff --check` 返回 0。当前 source-freeze 包含 15 份 Kotlin 文件（含两份保持不变的 M1 源/测试），manifest SHA-256 `c2c9445976824a3758c5bee484aadadf0b5fe60461173a1f0a3e975d742d9382`。原始 XML、静态检查 argv/rc、最终 source-freeze 见 [state-security 证据](证据/M4/state-security/)。统一构建与实际 M3/PG 互操作由链路/UI 证据记录，不能用本子任务 JVM fixture 冒充 G30 签名。

## 剩余验收与清理

M5 仍须在实际 G30 上证明 P-256 的精确 TEE 级别、证明链、私钥不可导出及签名成功，并记录实际 Ed25519 不支持探测；若结论不满足既定硬件约束必须停下来。M6 的未授权密钥、重放、过期等负例须使用真实 G30 签名导出；宿主 fixture 没有现场权限。真实 Room 持久化生命周期、以太网绑定和现场通道切换由后续真机验收覆盖。

本子任务未启动独立 Gradle/服务器/数据库或设备进程。测试临时 DataStore 目录在 finally 删除；构建产物由 UI owner 保留为交付物，统一 M3/PG fixture 的清理由 runner 负责。源、报告与原始证据保留；无临时私钥文件。
