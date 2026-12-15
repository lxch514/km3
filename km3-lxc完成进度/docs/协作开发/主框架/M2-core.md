# M2 core 与 video 非实时框架

状态：实现已完成 source freeze-v2，统一验收待 fresh 集成。首轮冻结后发现的 EOK 结果互操作缺陷已按 root 明确授权最小修复；本报告不代表整体验收通过。HEAD 基线 `0ee1967df6ea3219554bd6bea321878f209b0201`，保留原脏树；未运行远端或真实硬件、未提交。安全源与网络实现分离，IPC/RT、驱动/config、独立 fake 客户端分别由其他 owner 负责。

## 配置与进程契约

`km3-core --config FILE`、`km3-video --config FILE` 启动前都调用 `ValidateRuntimeConfig`，只接受 schema_version=2 且完整必需配置；不使用 deprecated g30_ip/g30_port。网络键为 `listen_address/listen_port/server_url/server_ca_file/heartbeat_interval_ms/heartbeat_timeout_ms/status_interval_ms`；直接绑定配置监听地址，不猜设备/接口/IP。server_url 空则禁用 C；WSS 连接失败、缺设备密钥只禁用云端，不阻塞本地 A。接口元数据 iface_g30/iface_uplink 由配置 owner 校验；core 不硬绑上联网卡，保留经配置路由切换 4G 的能力。

security 段三个路径：authorized_users_file、device_key_file、replay_state_file。ipc 段 command_endpoint/state_endpoint/video_endpoint 均为私有 `ipc://` 绝对路径，socket 由单一非实时事件线程构造、调用和销毁。运行时事件写 `storage.data_root/core-events.log`，0600、O_NOFOLLOW；正常板端 data_root=/data，宿主验收使用独立临时数据根。启动参数/配置错误可写 stderr，不记录命令原文、私钥或口令。

初次运行前需在由服务用户拥有的 0700 私有目录内执行 `km3-core --config FILE --initialize-security-state`。此操作只 O_EXCL 创建新状态文件并退出；已有文件拒绝覆盖，运行时缺失/损坏也拒绝启动，不静默清空序号。初始化不生成任何密钥，真实设备密钥生成/用户公钥预置仍属 M5。

本地授权格式冻结：`{"version":1,"keys":[{"key_id":"SPKI SHA256小写hex","spki_der_base64":"标准base64"}]}`。指纹复核，重复 key_id、坏 DER、错误曲线、非法 base64 拒绝。正式部署文件由 SSH root 控制、root:km3 0640，禁止 group/other 写与 other 读。生产还要求最终文件及每一级父目录root-owned、父目录禁止group/other写，并以O_NOFOLLOW逐目录遍历拒绝祖先符号链接。用户拥有的临时文件不能被正式bin采信；宿主只有单独测试target `km3-core-fixture` 在构造时注入临时TrustedKeys，复用同一网络/验签/准入实现。该target仅KM3_BUILD_TESTS，部署包严禁包含；生产CLI/config无权限绕过开关。device_key_file 为本地 raw64 libsodium Ed25519 secret，种子展开后的公钥后缀须匹配；不生成、不网络注册、不输出密钥。

## 安全链与结果层级

非实时 `CommandProcessor` 处理顺序：精确 schema/算法/UUIDv7/目标设备 → 仅本地信任表 P-256 验签 → ts+timeout 到期 → 正式 adjtimex 同步状态 → 每 key 严格递增 seq → command_id 去重 → A 在线的单一控制权 → 参数/能力/显式数值范围 → 持久化受理 → ACK → IPC 派发 → RESULT。ESTOP 要 Message.type、Estop.command.type=CMD_ESTOP、priority=1 三者一致，params 为空，仍检查签名、授权、有效期与防重放；它旁路普通待处理容量及运动权威/NTP 门。普通 COMMAND priority1 不能冒充 ESTOP。motion.stop 属普通受控命令，不借安全命令名绕权威。

`accepted=true` 仅表示 **core 安全门通过且已持久化受理**；不代表 RT 队列或物理完成。RT 明确拒绝转换为一次 RESULT failed/unconfirmed，不发第二个相反 ACK；其目标取自已验签的 Route，保留可信拒绝错误码。IPC 发送/断线/超时且可能派发均为 unknown/unconfirmed，不断言“未执行”。结果必须与 command_id/IPC request_id/目标匹配；不完整、矛盾或错目标的成功结果降为 Unknown，不制造成功。data 的其他字段保留。原始安全拒绝在 IPC 之前 ACK accepted=false，driver Submit delta=0。

序号范围沿用 M1 十进制字符串 1..uint64max，永不经浮点。文件保存高水位和最近256个序号；严格递增同时拒绝窗口之外旧序号。每个 command_id 的业务指纹和 pending/terminal 记录保留，不因掉线/重连重派；使用新 seq 的同业务重复命令仅返回保存结果。相同 seq 的重复先按 F5 拒绝。不同业务参数重复 ID 拒绝。异常重启时持久化 pending 转为 Unknown，先持久化恢复再提供服务；晚到 Confirmed 不能改写已经终结的 Unknown。

原子持久化流程为同目录随机 O_EXCL 临时0600文件 → 完整写 → fsync(file) → renameat → fsync(dir)。任何 Save 失败都会毒化当前 processor，停止新受理/派发，不能清错误后继续内存态运行。重启只从完整有效文件加载。进程拥有的 state 私有目录/文件和 root 控制的授权文件是不同权限边界。

正式时钟只读 adjtimex，不以“时间看起来正常”替代同步。测试通过独立 `Clock` 接口注入，生产配置不能关闭此门。RFC3339 时间原字节用于验签；到期计算显式解释时区，小于微秒的部分向下取整，最多提前不足1µs拒绝，绝不延长期限。不支持精确映射的 leap-second `:60` 到期计算 fail-closed。派发给 RT 的内部 deadline_mono_us 为当次墙钟剩余预算投影，并以 timeout_ms 为执行预算上限（未来签名时间不能延长执行预算），RT 不得重新从 timeout_ms 开始计时。

## A/C 与 IPC 契约

A 使用既有10字节帧和完整外部 `km3.protocol.Message`。frame.type、Message.type、oneof、frame.seq/Message.seq_num 必须一致。ACK/对应 RESULT 沿用原请求 frame SeqNum；无请求的 STATUS/HEARTBEAT 使用独立自增序号。完整 command_id 是跨通道结果关联身份，不能只靠16位帧序号。只有合法应用 HEARTBEAT 更新30秒存活时间，普通/错误命令不能占住直接控制权；发心跳间隔来自配置（模板5秒），心跳不喂运动看门狗。

C 为 Boost.Beast WSS 客户端，严格 TLS1.3、CA 验证、hostname 验证；无跳过验证选项，CA 文件空则系统 CA。连接异步进行，失败1秒起指数退避、最大30秒，本地A事件循环仍工作。WS建立后发 hello{device_id,protocol_version:"1.0"}；收 challenge{nonce:标准base64原32B,ts:原RFC3339}，按 M1 F4 输入签 Ed25519，回 auth{device_id,nonce,ts,sig}；仅收到带非空session_id的 auth_ok 后上报状态/接受云端命令。auth_fail 断开；未认证 command 不进入处理链。

所有 C JSON 外层为精确 `{type,id:UUIDv4,ts:RFC3339,payload}`。命令使用 M1 snake_case 九字段及sig_alg/sig原值，不对 params 数字字符串重格式化。ACK/RESULT 显式 snake_case；状态 payload 通过 protobuf JSON `preserve_proto_field_names=true` 输出，枚举使用符号名（如 CMD_CLIMB/VALIDITY_VALID），uint64 使用十进制字符串。省略的 proto 默认值没有测量来源；`valid_fields` 决定旧聚合数字可用性，不能将缺失值解释为0。

core→RT 内部 Request 保留完整外部 Message、channel、request_id 和单调 deadline。可靠 ROUTER/DEALER 承载 ACK/RESULT；PUB/SUB 只更新状态。core 不发送无条件 ControlIntent；RT owner 仅在实际有效消息准入/受理后从该消息本身刷新控制意图，队列满、拒绝或心跳均不喂狗。全局急停走独立路径，普通容量满也不阻塞。

状态保留源 boot_id/seq/源单调样本时间/received时间/clock_domain/有效位。相同 boot 乱序或重复序号不刷新新鲜度，旧 boot 退休后不能覆盖新 boot；延迟旧样本不因刚接收变新。RT状态陈旧则能力 unavailable、目标标 stale；没有RT状态时 mode=rt_unavailable、validity=MISSING，缺值不造零。RT mode=stop_unknown 原样转发，不改成已停成功。能力来自 targets[].supported_commands，按 M1 CommandName 映射给 Android 的 ConsoleModule.requiredCapabilities；不发明 mock 专属能力名。available/reason 独立保留，能力存在不等于动作可用。

## video/T03 挂点

video 只通过独立 PUSH→PULL 的 video_endpoint 向 core 周期注册相机目录（外部Message STATUS_REPORT、mode=video_catalog_only）；它不打开摄像头节点，不采集、不编码、不播放、不录像。cameras=[] 即空目录、总会话数0，不默认六台。配置了相机也仅报 unsupported、profiles为空、会话数0，不把“配置存在”误报“物理在线”。T03 实现后再提供经实测的可用profile/session能力；core只合并可信本地目录及其新鲜度。

## 证据与审查台账（持续补充）

原始 argv、退出码与完整日志在 [证据/M2/core](证据/M2/core/)。初次引用旧 build-host 生成头的编译失败已保留；随后改为临时目录 protoc 从冻结源生成。单测首轮拼写错误编译失败保留，修复后87断言零失败；补边界后91、104、109断言轮次均单独记录。109断言 ASan+UBSan 进程rc0却报告M1空base64 null指针 UB，此轮**不能记通过**；root已明确授权修复M1单点DecodeBase64空串提前返回空vector并补断言；签名/nonce上层仍拒空。M1原manifest/log保留，另存M2修复后hash。最后ASan以UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1运行。

独立审查已指出并正在修复：仅心跳刷新存活计时、无条件intent喂狗、ACK/RESULT请求序号配对、RT明确拒绝目标字段缺失导致误Unknown，以及授权文件root控制路径边界。最终通过数量、freeze hash、真实进程fixture路径与清理记录待统一验证后追加。没有以逐cpp编译或本单元计数替代完整CMake/ASan/TSan、独立fake客户端或实机验收。


## 安全事件可靠收据与容量

私有IPC Reply.state与PUB State都走同一ConsumeState；每个源boot的有序safety_events先追加到 `storage.data_root/core-safety-events.jsonl`，完整write+fsync(file)并持久化新文件父目录后才在后续可靠query携 `acknowledged_safety_event_seq/acknowledged_safety_boot_id`。不同boot的事件序号独立，重复不重复追加，PUB/可靠query乱序不降低收据高水位；缺序号、半条崩溃尾部、IO/容量失败都不悄悄确认或截尾，停止core新派发。boundary保留未确认journal并重发；每实例最新StopOutcome不替代完整未确认journal。外部状态保留stop_unknown，事件没有外部command_id时不伪造普通命令RESULT。

命令账本不静默淘汰command_id；这保证高seq重试不重复执行，但整体JSON复制/重写/fsync与长期容量是明确限制。读写统一64MiB预算；超限在替换前拒绝，保留可重载旧状态，受理失败ACKfalse且不派发。已派发命令结果若不能持久化，保留磁盘pending并只发布Unknown（含persistence_error），进程停止新受理，重启仍恢复Unknown，绝不发布未落盘的Confirmed。安全收据文件也限定64MiB，满则不再ACK并fail-closed。此阶段仅声明框架/mock容量内验证，未验证长期高频运行；独立持久索引/压缩/保留策略留后续冻结，不新增数据库依赖，也不删除仍需幂等的记录。


## 当前本地结果与交接

core 安全/持久化单元最终独立132断言、收据journal13断言，native与ASan+UBSan均退出0、零失败；sanitizer设置为 `UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1` 和 `ASAN_OPTIONS=detect_leaks=1`。M1空base64修复独立153断言，ASan+UBSan同样零告警。journal测试后又加了一处加载boot格式守卫，准确最终hash仍由统一套件重跑，未把前轮测试冒称最后hash已验。runtime最终翻译单元以-Wshadow/-Wconversion编译rc0，完整最终链接/宿主与ASan/TSan矩阵/arm64编译由fresh集成继续。

18文件首轮封存manifest为 `证据/M2/core/source-freeze.sha256.json`，SHA256 `f31406945e771cc788f016ec10d702a6b68b69e0cbd2461c800cd49c9c9a0c5c`。M1原manifest未改，批准的两文件latent UB修复前后hash另存 `m1-authorized-ub-fix.sha256.json`。首轮freeze后发现RT成功RESULT显式EOK而core门只允许空错误码，已报root解冻修复，v2待补。准确源/依赖/已验与未验、IPC字段、测试fixture隔离和临时产物清单见[HANDOFF](证据/M2/core/HANDOFF.md)。真实进程A/C输出fixture尚由独立fake客户端与fresh集成产出，不能用手写期望替代。


## v2 最小修复与最终交接

首轮freeze交叉核对发现RT成功RESULT保留既有error_code=EOK，而core只接受空success错误码。root批准仅修改 `command_processor.cpp` 的TerminalValid允许空或EOK及对应新命令fixture，未改RT输出掩盖问题。精确v2独立native为134断言/0失败、编译与运行rc0，原始证据 `eok-interoperability-native-*`。v2 manifest为 `source-freeze-v2.sha256.json`，SHA256 `4efc128d4a4552ec916a71d58e342d8f3ee06c2c7f95dce9c53dc79ce0a12d9f`；v1和全部失败/重试日志保留。最后134断言hash的ASan/TSan/完整链接交fresh集成，不把此前132断言ASan结果改写为最终134已验。

后续源码冻结不再修改；fresh `m2_integration` 负责统一构建、矩阵、实际进程正负例及源hash复核，`m2_fake_clients` 保存真实A/C status/ACK/RESULT输出fixture。正式root:km3信任文件在实际文件系统的正向链路仍待M5/M6；宿主只验证确定性权限策略和正式bin对UID fixture拒绝，fixture进程证据明确mock/host。临时 `/tmp/km3-m2-*` 产物清单与过期二进制警告见HANDOFF，由parent在独立preflight不再使用后按明确清单清理；本worker不删除别人测试正在使用的产物。
