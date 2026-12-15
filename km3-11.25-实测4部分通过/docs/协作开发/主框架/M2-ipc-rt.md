# M2 IPC、RT 与设备端统一集成

日期：2026-11-06。本文记录宿主 mock、PTY、确定性注入与交叉编译；不代表部署、板上 FIFO 或真实执行器验收。真实三进程联调由 [fake clients 报告](M2-fake-clients.md) 单列，不能把本文单元测试计作实机证据。

## 输入与边界

接手两份精确 HANDOFF 后，从新构建目录开始：此前 M2 的 14 个 IPC/RT/CMake 文件没有编译。保留所有既有 dirty 修改，不提交、不推送、不 sudo、不 SSH/ADB、不打开真实 CAN/RS485，不访问 harness。

本域接手及最小集成修复共 [22 个源码路径](证据/ARCHIVE-INDEX.md#entry-b43eab7f03e825f9f27b)；当前 [217 项输入清单](证据/ARCHIVE-INDEX.md#entry-344a30e35a88e328f36a) SHA256 为 `7d4708bd0d48a5d920ccaace0ed05cedd7cae9dca05ab140bed49196a74c6f26`。core 使用其最终 v2 18 文件清单，包含真实 RT `EOK` 确认兼容与原 M1 空 Base64 UBSan 修复；未据其早先独立结果替代本次统一构建。授权范围额外包含 Host 的已证 CAN 过滤缺陷、具体集成缺陷和 PMP 私有 mock 库的一行 codec 依赖。

第一版 216 项清单 SHA 为 `99670b4ac0ed90e30d37b22afcbca8a112f0684f8a9570c3c1373f3737a38e11`，保存在 `source-inputs-v1.sha256.json`。v1→v2 **只有** `test_rt_pipeline.cpp` 和 `test_rt_pipeline_discipline.cpp` 改动，修复 ASan 揭示的测试 fixture 问题；四个 none 服务二进制 hash 不变。早期 runner 的 `source-freeze` 标签与清单同名造成覆盖，已改为不同文件名并重建出与原日志完全相同的 SHA；失败和恢复记录均保留，没有把它当作源码漂移。

v2 清单 SHA `dafd2d25c4b262b5e6c6d906eecef0c5e8c7386b43fe8a6659fef3cf1a46c65c` 另保存在 `source-inputs-v2.sha256.json`。最终 v2→v3 只有三项：CMake、新增 `test_ipc_core_shutdown.cpp`、core/runtime.cpp 的 durable ACK 调度修复；[精确差异](证据/ARCHIVE-INDEX.md#entry-a4bd3d3c4db03098a4ee) 与 `core-durable-ack.patch` 单列。core 18 文件中仅 runtime.cpp 经 root 明确授权修改，其余与 core v2 一致。最终四个服务 hash 见 `none-binaries-v3.json`，不是旧 core hash。

实际 resolved model/effort、last_token_usage.input_tokens 不可得，均为 unknown；路由任务包估计不是实测计费证据。

## 落成行为与复审修正

- 非 RT ROUTER/DEALER 承载内部 protobuf 的 ACK、RESULT 和可靠状态查询；PUB/SUB 只负责可重复状态。私有 `ipc://`、0600 socket、同 UID 过滤、消息大小和 HWM 有界。保持外部 M1 proto/API 不变。
- RT 的普通命令/审批、控制通知、健康记录和快照全部通过预分配 SPSC。删除 intent/stop 原子邮箱。P1 先在 boundary 直接逐实例 `Host.RequestStop`，再通知 RT；控制环溢出先停止并锁存，计数可查，旧审批不能恢复动作。
- Host CAN 接收过滤采用真正的实例并集；任何有接收回调的缺/空过滤实例使 HAL 安装显式 `{0,0}` 通配过滤。核对 SocketCAN 实现确实传一个通配条目，不使用“零个内核 filter = 全接收”的错误假设。两种混合过滤回归保证集合外帧到全接收实例，有限实例不误收，内存 HAL 零发送。
- 软件模拟器在 Host 时间推进后独立采样已知模拟状态，首次创建仍为 Missing，保留原断言。反馈来源仍为 mock；WriteAck/Unconfirmed 不生成实物测量。这样修复 FeedbackReached 初次命令因永远 Missing 而无法受理的闭环死锁，没有放松 RT freshness 守卫。
- 只有完整 RT 校验通过且 Host 真正获得普通票据后才发送 active 意图。无效消息、普通环满、Host 资源满、查询和同通道 inactive 确认均不续租；通道切换重置 500ms/3s 预算。
- watchdog 恢复只接受新请求，要求**本轮全部实例停止 confirmed**、无持久 Unknown、非 ESTOP。RT 再做限值/新鲜度/epoch 校验，Host 只解除已交付 confirmed 的 watchdog 停止锁存，受理后才续租。新轮次在接收命令之前清掉旧确认，Submit 前再次核对 quorum。ESTOP 不自动恢复。
- 复审发现“成功审批已就绪→RT 下一周期超时→boundary 仍缓存旧 epoch”的竞态。审批现在有单调授权截止，Host 命令期限只收紧；boundary、Host Submit、实际派发前以真实单调时钟复查。确定性交错下修后新增 Submit/dispatch 均为 0。临时坏源反例真实产生 1/1，4 条断言失败 rc=1；生产源没有编译旁路。
- 全局停止对未批准停止策略的实例明确记录 Unknown，整体不伪报 confirmed，所有能力关闭；多实例完成依据取最弱值，与终态顺序无关。
- 每实例最新 StopOutcome 持续保留，Unknown 永久锁存。完整未确认安全事件日志有 256 条容量和递增 seq，PUB 重发、可靠 query 返回同一日志；core 按 source boot 和连续 seq 写盘/fsync 后确认，再回收。容量满显式计数并停止锁存，不宣称无限可靠存储。
- 已受理 ACK/RESULT 保留到发送成功；即时拒绝/查询也有有界可靠积压，阻塞 peer 不挡其它 peer。真实 IPC 缓存背压以 64KiB 回显 ID 触发，断言背压计数大于 0，排空后每条 ACK→RESULT 完整有序。
- stop 响应 tracking 256 槽满时，P1 仍实际执行，回复 accepted=true，再给明确 Unknown RESULT；不返回“未受理”掩盖已经执行的停止。
- Shutdown 逐实例停止，处理 Close 生成的终态并重复排空后再析构，留 200ms IPC/安全日志交付预算。未交付明确返回 EDeviceBusy、输出各积压计数；没有 peer 确认的 fixture 退出 rc=3 是明确保留状态，不写成功。runtime 异常边界先执行不依赖 map/序列化的 FailClosed，再尝试收尾。
- CMake 自动注册仍为软件目录 descriptor 聚合；PMP 生产 OD 守卫保持。checker(c) 统一解析字面量与聚合入口的执行作用域，拒绝注释、if(FALSE)、未调用函数、提前 return；聚合 helper 全文 SHA 对应已审查形态。原 (a/b/d/e) 与 HEAD 逐段字节相同，见 `checker-preserved-sections.json`。
- 联调发现 Shutdown 的 200ms 与 core 固定 1000ms piggyback ACK 不兼容。core 现仅在 boot/持久化 ACK 真正推进时立即调度可靠查询，发送背压时 10ms 重试；重复/重排 State 不形成查询反馈环。新测试直接运行真实 core 循环、私有 IPC 和落盘 journal：刚完成查询后产生事件，200ms 内收到已 fsync 的 boot/seq 回执，再次打开 journal 验证；无条件延长等待没有作为修复。
- `km3-core-fixture` 仅在 KM3_BUILD_TESTS 内构建，有显式编译 guard，无 install。它复用真正 core runtime/network/admission，仅信任表来源为进程 UID 的临时文件；生产 core 的 root 文件/父路径守卫没有 bypass。

## 验证结果

所有验收命令的实际 argv、开始时间、退出码、完整输出及失败重试在 [integration 证据目录](证据/M2/integration/)，命令索引为 `command-ledger.json`。下面不把 M1 原结果套到新源。

| 闸门 | 结果 | 原始证据 |
| --- | --- | --- |
| 冻结后 native Debug default build + CTest | 28/28，build/test rc=0 | final-v3-none-build / final-v3-none-ctest |
| ASan+UBSan，UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1 | 28/28，build/test rc=0，无 runtime error | final-v3-asan-build / final-v3-asan-ctest |
| TSan，setarch -R，完整插桩同版 ZeroMQ | 28/28，build/test rc=0，无 TSan 告警；系统库首次 26/27 rc=8 保留 | final-v3-tsan-zmq-* / final-tsan-ctest |
| arm64 Release，绝对 toolchain | default build rc=0；三个服务均 AArch64；未在宿主执行 | final-v3-arm64-build / final-v3-arm64-elf-proof |
| PMP 独立 mock 测试入口 | 6/6，配置/编译/测试 rc=0 | standalone-pmp-* |
| tools Python | 65/65，rc=0 | final-v3-tools-tests |
| 四机检闸门 | 四条分别 rc=0 | final-v3-gate-docs/drivers/deps/citations |
| 三生成器 | OD rc=1；CANopen/access 各 rc=0 | final-v3-generator-od/canopen/access |

保留 M1 原 20 个 CTest，并增加 Host、PTY、core security、安全 journal、durable ACK 私有 IPC、RT pipeline、bridge 和完整 FIFO 区间 instrumentation，共 28 项。内部断言：Host 11 tests/313 checks；PTY 8/65；config 31/196；core 134 checks；journal 13；RT pipeline 18/1216；bridge 2/210；FIFO 区间 1/12；真实 core/IPC durable ACK 1/15；原 HAL 102；安全共享向量 153。确切数量来自统一日志；`final-test-totals.json` 核对原 20 名称仍在、最终三套各 28/28 且 sanitizer 错误标记为零。旧硬件模板还实际走复制后的 CMake：默认 OD 负构建 rc=2、隔离 mock 构建/CTest rc=0，原加新增 10 tests/68 checks，见 `template-cmake-integration-second`。

完整区间 instrumentation 从调度 seam 返回 FIFO 成功时立即开启，到 demote OTHER 才关闭，包含启动报告和整个循环。其 new/malloc、IO/格式化、socket、mutex 拦截均有正控制；宿主 CPU mask 由 fixture 显式注入，并核对 boundary OTHER 与 exact affinity。它是权限无关的模拟调度成功路径，**不是实际 FIFO 或最坏物理响应时间证明**。

## 失败与重试

保留初次 RT 的 protobuf3.12 `has_query_state` 编译失败、CMake 新 target 未重新 configure 的失败、测试入口/工厂 const 签名编译失败、PMP mock 缺共享 codec 的链接失败、instrumentation 配置 fixture 失败。`recovery-round-first` 在前一步编译失败后误跑旧的 15 项二进制，明确不计新回归证据；后续成功重建的 16/17/18 项日志单独保留。

首轮 ASan 为 25/27：fixture 漏 nothrow new 重载使 libzmq 的 ASan new 与自定义 free 不匹配；stop256 测试逐条睡眠在 ASan 下跨过 500ms，使槽提前释放。只补完整 allocation 重载和先 burst 257 请求，未关闭 sanitizer 检查、未改生产容量/期限。修后重新封存并串行全跑 native 与 ASan 27/27。

TSan 系统 libzmq.so.5 首次为 26/27、rc=8，栈是库内 socket 创建与后台 epoll_ctl 的 FD 告警；仅 C API 的独立 client/server 循环亦 rc=66，同一库内偏移，没有 km3 对象。经 root 明确授权，只在 /tmp 从官方 ZeroMQ v4.3.4 获取 commit `4097855ddaaa65ed7b5e8cb86d143842a594eebd`（git archive SHA `0d2bac7cabcf7ac55244ad1101e0180aeb6eed713bb983b4d3ea1669fce0fcdd`），使用完整 `-fsanitize=thread` C/C++/链接插桩构建；未使用官方会关闭 memory/atomic 插桩的 ENABLE_TSAN 快捷开关。首次未对 configure 的 try_run 加 setarch 导致特性误检，也保留；验收采用 fresh setarch 配置目录。没有安装系统包或改正式 pkg-config，fresh 框架仅任务级 pkg-config/RPATH 指向该库，`ldd/readelf` 证明实际加载。库 SHA `88ed5c2830fcb6357176185458b1ffc11e11d6f9be9cbad4a1fd2f02e07d1a79`、完整 flags/platform 在 `libzmq-tsan-environment.json`；独立最小 50 轮 rc=0，最终框架 28/28 rc=0。此结果限定于完整插桩验证环境；系统库原失败没有被静默抹掉，没有 suppression、ignore_noninstrumented 或关闭 TSan 检查。

关闭回执反例以反向重建的 core v2 runtime 精确 SHA `7e1a9a7653e169e59b0f0c9d6b9aa2f868257aee7fe35b905ba510d59b8930fb` 编译：刚查询后事件已落盘但 202.5ms 内无 ACK，rc=1；修后约 12ms、15 checks rc=0，最终三套均实际跑此测试。新测试首次误含不存在头的编译 rc=2/首次执行 rc=127、模板 CMake fixture 首次漏测试头 rc=1 也保留，后续完整成功日志分别单列。

旧审批反例临时源只移除授权截止检查/期限收紧，`expired-approval-counterexample-third.log` 明确 additional Submit=1/dispatch=1、4 failures、rc=1。修后 `stable-target-tests.log` 及最终 suites 为 0/0。counterexample-second 的正则未匹配格式化代码失败也保留，不能把该 rc1 当漏洞反例。

OD 检查最初漏 `--model` 的 argv 错误 rc=2 保留；正确 `--model pmp4010 --check` 返回既存 rc=1，仅来源 SHA 注释漂移，未修改 OD 或生成物。deps 仍提示 Python3 映射 unknown，不称零警告。

## 未做与可信边界

没有真板 FIFO/CPU4–7、CPUs0–3、PREEMPT_RT 时延、真实串口 TEMT/RS485、物理停止/制动、CAN TX 或现场值验收；M5/M6 仍需实际 root 信任文件链路。期限检查限制新派发，不抢占已进入的物理事务，不证明硬件 TX 完成上界。

有限 RAM 无法向永不读取的 peer 承诺无限回复/事件可靠性。拒绝/查询积压上限 8192，安全日志 256，Shutdown 200ms；耗尽/未交付明确失败锁存并保留计数，不能写成“所有异常都已可靠交付”。当前回归实际触发 IPC 背压与安全256溢出；未逐类注入所有 allocator/第三方异常，FailClosed 全实例 mock 停止与常规 Shutdown 已验证。

边界外 owner 的 PTY/模板/core 原始证据保留，本文统一构建覆盖最终 source。源码与请求报告、证据留在工作树；构建目录和临时坏源反例刻意保留供复核，unit 自建 socket 目录在析构清除。本域工具会话中的构建/测试均已退出；清理检查另观察到同目录的并行独立 ASan CTest，已通知 root，未终止进程且不再删除 fixture 目录。实际清理了哪些临时路径与该观察见 cleanup.json。fake 联调进程由其 owner 单独清理。
