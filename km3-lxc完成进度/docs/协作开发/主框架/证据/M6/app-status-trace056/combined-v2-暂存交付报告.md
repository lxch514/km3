# app-status-trace056 combined v2：暂存交付，未应用

当前集成候选是 `/home/zakiu/km3/tools/testing/app-status-trace056/combined-v2.patch`，包含 6 个生产 Kotlin 文件。原 v1 补丁和全部旧证据保留；v1 存在同键归属歧义，已经被 v2 取代。本次没有修改 source78、应用补丁、构建完整 Android 工程或安装 APK，没有网络/SSH/ADB/硬件动作。

## 精确产物

- combined-v2.patch SHA256：`4e5a8cca88aca4d37787a57bd152e46d6f4dc88ff11a18fcf5713e6c4339a1b3`，31570 bytes。
- baseline-v2.json SHA256：`edd0d55590ddf30bad05ab6015b80aa9253993656ee22f0550ede25146d8efc2`，记录 5 个既有修改文件；第 6 个为新增 StatusTrace.kt。
- 原 v1 patch SHA256 仍为：`ec953c30873ec6eb9cef1ff528142a06efbe59d2a016fa5d9efa17de2e8ea21b`，未覆盖。
- source78 权威清单 SHA256 仍为：`270f4f8eedb33fe6f0867f356866fc9670cd4b9556b0820216fc1e97d4ab7320`。最终显式重读全部 78 个输入，哈希/符号链接全部一致，见 `source78-recheck-v2.json`。
- 各暂存源哈希见 `delivery-manifest-v2.json`。`v1-to-v2-review-only.patch` 仅用于审查新增的两个修复，不是应用指令。

现有修改范围为 DeviceLink、LinkProtocol、DefaultConsoleRepository、ConsoleViewModel、ConsoleApp，加新纯 Kotlin StatusTrace。新源码和补丁仅位于指定 tools/testing 暂存目录，证据仅位于本目录。

## 两类明确分开的修复

### A 发送帧序号正确性

原 source78 的 DeviceLink.write 在 writeLock 内递增帧头序号，但 LinkProtocol 构建的外层 Message.seq_num 仍为默认 0。心跳内部 Heartbeat.sequence 是另一个业务字段，不能代替外层序号。现有 Core ReadBody 对 `message.seq_num() != frame.seq_num` 直接 Close；该接收合同位于 `device/src/core/runtime.cpp`，本次读到的 SHA256 为 `5157fefbd74b072f793009e8eefdb289e4ec85edfaab0c1085b1d10e1d20109c`。

v2 在原发送 mutex 内分配 16-bit 帧序号，再通过 LinkProtocol.encodeDirectFrame 把同一值设置进外层 Message.seq_num 并编码。初始心跳、定时心跳、普通命令、ESTOP 共用同一出口；65535→0 和重连首帧均使用同一赋值规则。没有重置原进程帧计数，没有改 Heartbeat.sequence、Command.command_seq、Command payload、canonical、签名、key_id、通道权威和写超时。

这是修复现有互通实现的**源码级缺陷**。协议文档没有逐字规定头序号必须等于外层序号，本报告不把现有 Core 合同冒充 F1 明文要求。此处没有运行 native Core，也没有取现场流量，不能据此宣称已证明现场 TIME-WAIT 或连接中断的原因；实际运行 ELF 与源码绑定、062 旧版被动证据由主会话独立处理。

### 追踪归属与导出锁范围

v1 的 first/last 选择可能在同一 boot/seq/arrivalKey 有多个记录时误记阶段，尤其跨 generation 的旧 accepted + 新 pending。v2 统一处理：**同键候选超过 1 个，一律不赋此阶段时间**，每个歧义 Repository/Compose 调用计一次 `attribution_ambiguous_stage_dropped`；不依据回调顺序、已接受状态或最新 generation 猜测。旧记录已有判定/时间保持不变，新的歧义记录保持阶段空值。无候选另计 unmatched_stage_dropped，页面重复提交另计 compose_repeat_ignored。

Report/Connection 现在是不可变值。导出先在锁内复制最多 64 份报告、16 个连接事件和定长计数/窗口字段，随后在锁外排序统计和格式化 JSON。同步与复制仍有开销；本次未测量 Android observer 开销，不宣称零干扰。schema 升为 `km3_app_status_trace056_v2`，公开字段、字符串白名单和错误隔离保持严格边界。

## 执行证据：原始失败与成功均保留

所有测试仅在 owned 输出中编译指定 Kotlin 文件和既有 generated Km3.java，使用本地缓存 Kotlin 1.9.20、protobuf-javalite 3.24.4、JUnit 4.13.2；未调用 Gradle，也未写入原 app/build。SDK android.jar 只作为类型类路径；假 EthernetConnector 只返回进程内流，不打开 Socket 或 Android 网络。AndroidClock/BuildConfig 有明确 JVM 夹具，不冒充 Android runtime。

| 命令 | 编译 / JUnit 退出码与结果 | 原始日志 |
| --- | --- | --- |
| `python3 /home/zakiu/km3/tools/testing/app-status-trace056/tests/run_frame_v2.py --variant source78` | javac=0，Kotlin=0，JUnit=1；6 项全部在既有 Core 等式断言失败 | `v2/source78/run.log` |
| `python3 /home/zakiu/km3/tools/testing/app-status-trace056/tests/run_frame_v2.py --variant combined` | javac=0，Kotlin=0，JUnit=0；OK (6 tests) | `v2/combined/run.log` |
| `python3 /home/zakiu/km3/tools/testing/app-status-trace056/tests/run_frame_v2.py --variant combined --include-existing-link-tests` | javac=0，Kotlin=0，JUnit=0；OK (29 tests) | `v2/combined-regression/run.log` |
| `python3 /home/zakiu/km3/tools/testing/app-status-trace056/tests/run_isolated_v2.py --prior-v1` | Kotlin=0，JUnit=1；19 项中 2 项归属回归失败 | `v2/trace-prior-red/helper-tests.log` |
| `python3 /home/zakiu/km3/tools/testing/app-status-trace056/tests/run_isolated_v2.py` | Kotlin=0，JUnit=0；OK (19 tests) | `v2/trace/helper-tests.log` |
| `python3 /home/zakiu/km3/tools/testing/app-status-trace056/tests/schema_check_v2.py` | rc=0；2 个真实导出 JSON 的严格键/枚举/UUID/uint64 白名单检查 | `v2/schema-check-v2.log` |
| `python3 /home/zakiu/km3/tools/testing/app-status-trace056/finalize_v2.py` | rc=0；78 输入不变，内部 git apply --check=0，未 apply | `patch-check-v2.log` / `source78-recheck-v2.json` |

新发帧 6 项使用同一个测试源分别运行红/绿版本，通过真实 DeviceLink.write 和真实 FrameCodec 解析输出：第二心跳 header1/body0、显式重连 header2/body0、自动重连 header1/body0、COMMAND header1/body0、回绕 header65535/body0、并发 ESTOP header1/body0 在原版全部失败。修复版全部相等。命令与 ESTOP 的内层 protobuf 做 byte-identical 比较，canonical 保持相同，使用 JVM 生成测试 P-256 密钥对并验证原 ECDSA 签名、key_id 和最大 uint64 command_seq 不变；测试密钥只在进程内，不写文件。并发 12 个普通/12 个急停请求验证无并行输出写入、线序 0..24 唯一递增。

29 项是在同一隔离编译中加跑原有 FrameCodecTest（8）、LinkProtocolTest（11）、DeviceLinkTest（4），加新 6 项；涵盖金向量、原过滤、命令字段、CRC/截断拒绝、断连、心跳超时、阻塞写有限预算和不重放旧命令。不能据此推断全部 Android 测试或硬件通过。

19 项追踪/VM 测试包括 v1 的窗口、1Hz、RT 序号步长 2、溢出、boot/重连、异常隔离、并发快照、计数饱和、角色撤销守卫等边界，额外明确覆盖旧 accepted + 新 pending 的跨 generation 歧义。旧版回归报 `expected repository_accepted 1 but was 2` 和 `expected 0 but was 1`；v2 不再记错记录。VM 使用 API 夹具，与完整 Android/Hilt/Compose 构建仍有区别。

初次红版隔离编译曾两次因 Java 生成类与 Kotlin 输出类路径含旧重复类而失败，原始错误完整保留为 `v2/source78/run-previous-001.log`、`002.log`；这两次是测试环境错误，不计入源码缺陷复现。改为清理 owned 输出并分开 Java/Kotlin class 目录后，两边编译成功，才得到上述有效红/绿结果。

所有编译输入（指定源码、生成 Java、测试、夹具、JAR/SDK）SHA256 与字节数见各 `v2/*/inputs.json`。这不是 APK 绑定或可重复构建证明。

## 集成和验收边界

所有源/补丁仍为暂存。等待主会话整合 GO；当前 060 已结束的协调结论不授权本 worker 修改源或安装。旧 054 继续 CLOSED，不要求先用已知缺陷的旧 APK 跑完 A；任何 APK/源码变化后必须建立新 scope/new bindings。

完整 Android 工程/Hilt/Compose 编译、现有全部单元与 UI instrumentation、资源标签在 G30 上完整可提取、Release 无采集、APK 安装、A 实际互通和状态刷新实机测量均待完成。只在这些集成闸门后使用 `测量判据-预声明-v2.md`；该文件在 trace056 实机测量前固定容差，并要求 attribution_ambiguous_stage_dropped 为 0。B 未计量；Compose SideEffect 不冒称真实显示帧。

清理：owned v2 隔离 `classes`/`proto-classes` 已删除；保留红绿/历史失败日志、输入 pins、复跑脚本、纯测试/夹具、两个版本暂存源和补丁供审查。没有改其他人的文件、harness 或远端状态。
