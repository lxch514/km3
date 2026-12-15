# M1 共享安全库与跨语言向量

本子任务只交付非实时安全辅助及宿主证据，未做部署、真机签名、Keystore、网络或硬件操作。HEAD 基线 `0ee1967df6ea3219554bd6bea321878f209b0201`；没有提交或回退现有脏树。

## 接口与链接边界

`common/include/km3/security.hpp`、`common/src/security.cpp` 实现命令规范化、P-256 验签、SPKI 指纹、标准 base64、F4 输入及 libsodium Ed25519。`common/include/km3/json_protocol.hpp`、`common/src/json_protocol.cpp` 实现完整 `{type,id,ts,payload}` 命令/急停封装与 ACK、既有 `ErrorCode` 名称映射。外层 `id` 校验 UUIDv4；外层 `ts` 与签名 `payload.ts` 是独立元数据，不互相覆盖。独立 ESTOP 要求完整签名字段、`command_type=estop`、priority=1；绕过队列不绕过验签。

CMake owner 负责新增独立 `km3_security` 目标，源码为上述两份 `.cpp`，PUBLIC 依赖 `km3_common`（既有错误名/结果类型）、OpenSSL::Crypto、libsodium、nlohmann。`km3_common`、`km3_core` 和 RT 目标不得反向链接安全库。安全库分配内存、解析 JSON、执行密码操作，只能在非 RT 线程使用。测试 `common/tests/test_security.cpp` 自带 main；CMake 宏 `KM3_SECURITY_VECTORS_PATH` 指向源树唯一向量文件。

Kotlin 新增实际包 `com.km3.console.security` 的 `CommandSecurity.kt`；纯 JVM 协议逻辑，未引入 JNI/Android API/第三方 JSON 包。`android/app/build.gradle.kts` 仅加 `sourceSets.getByName("test").resources.srcDir("../../common/test_vectors")`，这是父会话明确批准的资源挂接。JCA Ed25519 验证是宿主向量辅助，运行时提供者可用性另行验证；Android 命令签名仍只使用 P-256，本任务不宣称低 API Android 上 Ed25519 提供者可用。

## 规范化契约

权威来源 [RFC8785](https://www.rfc-editor.org/rfc/rfc8785) §3.1、§3.2.2、§3.2.3。API 明确是**完整命令 schema 的 JCS 子集**，不是任意 JSON canonicalizer：只接受精确九字段 `device_id,command_id,command_type,params,priority,timeout_ms,ts,command_seq,key_id`。输出顺序为 `command_id,command_seq,command_type,device_id,key_id,params,priority,timeout_ms,ts`。拒绝额外/缺失字段、重复键（含转义后相同键）、非法 Unicode、错误类型与未支持的任意 JSON schema。

`params` 所有值为字符串，键按未转义 UTF-16 code unit 比较，补充平面字符不会按 UTF-8 排错。控制字符使用 JCS 小写转义和规定短转义；`/` 保持原字符；中文及其他 Unicode 原样 UTF-8；不做 Unicode normalization。`priority` 为 1..5，`timeout_ms` 为 1..uint32max，这些整数均能由 binary64 精确表示；JSON 的等价数字写法按 binary64 解析后输出十进制整数。任意浮点值/数组不在 schema 内，直接拒绝，未宣称实现 RFC 附录 B 任意浮点序列化。

`command_seq` 仅接受十进制 **JSON 字符串**，范围 1..18446744073709551615，无前导零，从不经浮点；`ts` 校验 RFC3339 格式和日历范围，保留大小写、时区和小数精度的原文本，未做 UTC 转换或 leap-second 历史真实性判断。到期计算、墙钟同步、防重放窗口在 M2 集成，不属于验签成功的含义。

算法标识固定 `ECDSA_P256_SHA256_DER`，不在九个待签字段中。公钥是完整 canonical SPKI DER、命名 P-256；指纹是其 SHA-256 小写 hex。拒绝非 P-256、显式 EC 参数、损坏 DER、尾随公钥/签名字节、非最简 DER、非法/非标准 base64。`VerifyCommand` 仅从调用方显式传入的本地可信 `key_id -> SPKI DER` 查找，并二次核对指纹；无网络接受可信密钥入口。

命令类型字典为 `climb.set_velocity,motion.stop,suspension.set_position,thruster.set_output,lift.set_position,brush.set_enabled,suction.set_enabled,airknife.set_enabled,estop,config.update,device.reboot`。CLIMB 使用父会话最后确认的 `climb.set_velocity`；不引入 `motion.climb` 别名。proto Converter 尚未接入，字段/映射由另一 worker 的 M1 proto 契约冻结；本任务不修改 proto。

F4 精确输入为 UTF8(`km3-auth-v1`) 00 UTF8(device_id) 00 nonce32原始字节 00 UTF8(ts)。认证 device_id 禁止 NUL，以免分隔歧义。libsodium 完成 Ed25519 签名/验签；函数只收原始密钥，不读取或写入密钥文件。

## 唯一向量与验证

[唯一 JSON](../../../common/test_vectors/security-v1.json)（仓库路径 `common/test_vectors/security-v1.json`）由 C++/Kotlin 测试实际读取。4 个正例覆盖中文、控制字符、转义、补充平面 UTF-16 排序、不规范化字符串、seq>2^53、uint64max、uint32max、ESTOP 和等价数字写法；43 个 schema 负例、7 个非法 base64、5 个非法 P-256 DER 签名、P-384/显式参数公钥及 F4 签名已知答案。ECDSA 固定向量只验签，不比较新生成随机签名。

所有密钥都是离线公开 fixture：P-256 scalar=1、Ed25519 seed=00..1f，完全没有现场可信权限，严禁预置。没有访问或复制板子/G30 私钥。生成器保存在[证据目录](证据/ARCHIVE-INDEX.md#entry-36dba60e501c302f7427)，重新运行会产生新的随机 ECDSA 签名字节，但不改变 canonical 签名输入。10 字节帧黄金向量仍指向原 `device/tests/test_frame.cpp` 与 `FrameCodecTest.kt`，原断言未改。

逐条命令 argv、rc 与完整 stdout/stderr 都保存在[证据目录](证据/ARCHIVE-INDEX.md#entry-c411f76b83f456f32a10)。初次 launcher 使用 Popen 后未取得退出码、日志为空，保留 `rc=null`，不计作验证。随后改为等待子进程并记录 rc；前后测试轮次各自保留。

| 本子任务实际运行 | 结果 | 原始证据 |
| --- | --- | --- |
| 初轮独立 g++ native | rc=0，126 checks / 0 failures | `cpp-first-build.*`、`cpp-first-run.*` |
| 修复外层 id/ts 后 native | rc=0，142 checks / 0 failures | `cpp-envelope-build.*`、`cpp-envelope-run.*` |
| 加 DER/曲线负例后 native、ASan+UBSan | 各 rc=0，148 checks / 0 failures | `cpp-native-*`、`cpp-asan-*` |
| 最终 native、ASan+UBSan | 各 rc=0，152 checks / 0 failures | `cpp-final-*-build.*`、`cpp-final-*-run.*` |
| 新 Kotlin 安全向量 suite | rc=0，4/4 | `kotlin-gradle-run.*`、`kotlin-final-gradle.*` |
| Android 全量 JVM 单测 | rc=0，12/12（原 frame 8 + security 4） | `kotlin-all-final-gradle.*`、两份 `TEST-*.xml` |

Gradle 有既存 kapt 未识别选项警告和 FrameCodecTest cast 警告，未删改既有断言。CMake/交叉编译/完整工程/TSan 由父会话和 CMake owner 独立记录，不以此处的独立 g++ 编译替代。未运行真机或接收真实帧。

## 审查修复与剩余边界

独立 reviewer 指出最初封装仅有 type/payload，漏了通信协议 §3.1 的 id/ts；已修为四字段封装并补往返、缺 id、错 ts 类型、非法 UUID 负例。自行复核补上编码器非法 UTF-8 转为 `EInvalidRequest`，不让 nlohmann 异常穿过 Result API。

此里程碑提供验证原语与严格载荷解析，不建立信任、保存序号或执行命令；M2/M3 必须按 `解析 -> 本地授权表 -> 验签 -> 反重放/过期/墙钟检查 -> 权威控制/幂等 -> 派发` 集成，不能把 ParseCommandEnvelope 成功当验签成功。M4 仍须 Keystore TEE 密钥生成、证明链及真实签名验收。安全关键代码仍需人工审查与实机验证，宿主测试不替代这些要求。

## 封存与清理

安全源、测试、向量及 Android 资源配置共 10 文件已封存于 `证据/M1/security/source-freeze.sha256.json`（manifest SHA256 `1cea57b03029ccdbe67ea9c6763a27a0730726f7b85f1cd303d4c8134a5d4b81`），最终 `git diff --check` rc=0。后续统一 CMake 验收须核对这些 hash；报告和原始证据仍可追加。

离线 fixture 临时 PEM、显式参数 DER、临时生成脚本与 Python bytecode 已删除；独立测试二进制 `/tmp/km3-m1-security/test_security*` 已清除。正式源、共用向量、生成器与原始证据保留。未修改 CMake、proto、驱动、架构文档或 harness；没有递归委派、commit/push 或远端操作。
