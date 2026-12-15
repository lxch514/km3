# M2 独立假客户端与宿主集成验收

最新实际首轮 `run-001` 返回 rc=1：18 场景通过、8 失败、3 待验、83 条断言；不构成 M2 整体通过。聚焦修正后尚未第二轮复跑，完整续跑交接见 [HANDOFF](证据/M2/fake-clients/HANDOFF-run001.md)。

本任务提供真实设备端进程的独立 localhost 测试 peer，不替代 M3 server 或 Android 实现。没有 SSH、ADB、真机网络、真实串口/CAN、SYNC、sudo、提交或部署操作。证据级别仅为离线协议与宿主 mock；硬件效果、G30 TEE 和实机联调仍待验。

## 交付与可重跑入口

- `tools/testing/fake_g30.py`：10 字节帧、CRC、完整 protobuf `Message`/独立 signed ESTOP、P-256/SHA-256/DER、精确九字段 JCS 子集、完整 JSON 封装。`command_seq` 始终以规范十进制字符串签名，protobuf 保持 uint64。
- `tools/testing/fake_cloud.py`：临时 localhost CA/TLS1.3、WS upgrade、hello、32B challenge、独立 F4 Ed25519 验签、auth_ok、heartbeat/status/command/ack/result peer。所有 listener 固定 `127.0.0.1`，端口支持 0 动态分配。
- `tools/testing/verify_device_framework.py`：启动本轮统一 `km3-core-fixture`、`km3-rt-controller`、`km3-video` 宿主 ELF；core fixture 仅从本地测试文件注入离线 TrustedKeys，复用同一 network/crypto/admission 实现，正式 root 授权文件正向链不在本测试内，仅绑定 software mock 实例。通过安装的 libzmq runtime 订阅内部 `State` 并使用只读 `Reply.state` 查询实际 Submit/RequestStop 计数（不发控制意图、不确认安全 journal）；没有 pip/sudo 安装步骤。使用 `strace` 记录三进程文件与 socket 系统调用，核对显式配置但未绑定的物理端点没有 open，且不存在 AF_CAN socket。
- `tools/tests/test_device_framework_clients.py`：11 项离线检查，包括 M1 共用 4 个正向、43 个非法 schema fixture、P-256 已知验签、F4 已知答案、旧黄金帧、坏 CRC/长度、uint64max、完整 signed ESTOP 和网络地址限制。

依赖为宿主已有 Python3、cryptography、protobuf、protoc、OpenSSL/libzmq runtime、strace；无生成文件提交。protoc 通过 `/tmp` descriptor set 接入 Python 动态消息，避免宿主旧 protoc 与新 Python protobuf 的 generated-code 不兼容。

```sh
python3 -m unittest discover -s tools/tests -p test_device_framework_clients.py -v
python3 tools/testing/verify_device_framework.py \
  --core-fixture /absolute/host-build/km3-core-fixture \
  --production-core /absolute/host-build/km3-core \
  --rt /absolute/host-build/km3-rt-controller \
  --video /absolute/host-build/km3-video \
  --evidence /absolute/new-exclusive-evidence-directory
```

集成目录必须尚不存在；每次失败/重试使用新目录。脚本不构建二进制。退出码 0 表示全部实现且通过，1 表示失败，2 表示存在待验；待验不会计为通过。`scenarios.json` 与逐条 `assertions.json` 是判定来源，不能只看 console 摘要。

## 观测与限制

Runner 记录命令 argv/rc/完整 stdout/stderr、三进程 syscall trace、A 完整收发字节、C 完整 JSON、IPC State 原始 wire 字节、输入与结束时 binary/schema/fixture hash。每个拒绝场景核对实际 `DriverHost.Submit` 增量为 0，不能从 ACK=false 推断。未签名/改签 ESTOP 另等待 500ms 看门狗进入不活动窗口，再核对 Submit 与 RequestStop 双计数增量为 0；该证据是隔离窗口 delta，不冒充逐 request 的 trace 归因。

测试密钥全为本次临时 localhost fixture，既不是板子私钥、G30 Keystore 私钥，也没有任何现场授权。信任表只供临时 mock 进程。完成后脚本终止全部子进程、关闭 socket/ZMQ、删除临时 TLS 和设备 fixture 私钥；公共配置、journal 与日志保留供复核。

墙钟使用正式代码的 `adjtimex` 同步判断，runner 只以 modes=0 查询，从不修改系统时间或关闭同步防线。宿主同步时运动正向可验；未同步时正向场景应失败，并由 owner 的正式 Clock 注入单元覆盖 fail-closed 分支，不能伪造运行成功。普通队列已满时 ESTOP 旁路、矛盾成功结果拒绝等暂不能通过外部客户端确定注入的场景会明确标待验，需合并对应 owner 的确定性单元证据，不能将无可观测 fullness 的网络 flood 当作证明。

## 当前验证记录

离线最终命令 rc=0，`Ran 9 tests ... OK`；独立假云端自身 localhost TLS/WS 自检 rc=0、20 条断言，覆盖两次连接的 TLS1.3、hello/F4、auth_ok、heartbeat、command、ACK→RESULT 与 Unknown 保留、断线重连和清理。该 20 条只证明测试 peer 自身，不计为真实 core 或 M3 验收。原始日志和命令在 [证据目录](证据/M2/fake-clients/)。初轮 9 tests/3 errors（旧 protoc 生成器、向量字段名），次轮 9 tests/2 errors（Python3.10 不能直接解析纳秒小数）已修；这两轮原始输出仅保存在会话 tool transcript，磁盘 `initial-failures.json` 如实记录此限制，没有补造原始日志。

宿主三进程集成尚待本轮统一 test-only core fixture / 正式 core / rt / video binaries ready；本报告不会把脚本存在或离线 9 项通过计为宿主进程验收通过。


## 交接 checkpoint

源码只修改/新增本报告、三个 `tools/testing/` Python、一个 `tools/tests/` Python 与本证据目录。当前没有运行任何 M2 production 进程；没有遗留子进程或监听端口。假云端自检临时目录与私钥已删除。

待真二进制 ready 后，由本任务续跑上述三进程命令，使用全新证据目录；冻结运行前后 binary/schema/source hash 并保存失败和重试。当前运行级待验包括所有三进程场景。脚本已实现的覆盖包含 A/C ACK→RESULT、实际 Submit 计数、正常/改签/未授权/过期/重放、未知目标/非法参数、坏 CRC/长度/oneof、未签名或改签 ESTOP 的 Submit/Stop 双计数零增量、A 优先权、C 改写参数、重复 ID、跨 core 重启高水位、uint64max、JSON 数值 seq 拒绝、Unknown、500ms/3s 看门狗与全 mock stop、独立 signed ESTOP。State 发布为 1Hz，watchdog 断言明确计入采样预算，精准期限仍依 owner 的确定性单元。

需要合并 owner 较低层级证据的三项仍明确 pending：未同步墙钟的 Clock DI、矛盾 success/确认依据的结果映射、normal 队列已满时急停旁路。已向 driver owner 请求使用 mock unconfirmed / 现有容量配置建立真实 pending-full 场景，无生产调试旁路；若可行将在续跑时纳入，若不可行保留 E2E 限制。

内部路由记录：requested `laborer / gpt-6.1-sol / high / fork_turns=none`；resolved model/effort metadata unavailable，不能声称已验证路由成功。最新 actual `last_token_usage.input_tokens` 不可得，记 unknown；本次精简任务包与工具文本保守估计低于 100K（估计，非实测），仍低于 240K 复用警戒。


## 续跑适配（统一产物等待中）

root 已冻结新的生产信任策略：正式 `km3-core` 用户授权表必须满足 root 所有权及完整可信父路径，CLI/config 没有 UID 绕过。runner 要求同时提供 `--core-fixture` 与 `--production-core`：fixture 启动时必须打印 `HOST MOCK TEST ONLY; injected offline TrustedKeys`，每个场景记录其身份；正式 core 使用同一有效配置与当前 UID0600 临时信任表，必须在启动前返回 rc=2，并输出具体 root 本地授权路径守卫诊断。该负例不证明 M5/M6 的正式 root:km3 正向授权链。

A/C 假 peer 每 5s 发合法 HEARTBEAT。普通 command 不充当保活。A 客户端对所有 ACK/RESULT 验证请求帧 seq，并检查外层 frame seq 等于 protobuf Message.seq_num；正向场景固定 seq=42。另外两项纯 socketpair 测试验证错误 seq 被拒和 heartbeat 的 UUIDv4/ts/type/oneof/header seq 完整性，离线测试现为 11 项。

新增配置 `drivers.queue_capacity=1,max_pending=1` 的独立进程场景：第一条 unconfirmed 命令保留在途 slot，通过只读可靠 IPC query 观测真正 Host Submit 后立即发送第二条；观察明确 EDEVICE_BUSY，再发完整 signed ESTOP，核对普通 Submit 不增加、所有 mock RequestStop 被调用。该场景只证明配置的普通 pending 容量旁路，不冒称 normal64 ring 已满；normal64 用 integration owner 的确定性单元分级补证。

原 `source-freeze.json` 与 9 项日志保留为首轮 checkpoint；续跑版本另封存 adapted 的日志/hash，不抹去旧快照或失败。当前 actual input token metadata 仍 unknown，保守估计此续跑上下文低于 160K（非实测），低于 200K checkpoint 触发建议。


### 当前 ready 版新增场景

- 正常 A/C peer 每5s合法心跳；另建无自动心跳的假 G30，每1s发坏签名 command，要求至少20个拒绝 ACK 后仍在27..34s断线，证明拒绝命令流不能代替30s合法 heartbeat。测量前等待旧500ms watchdog结束，避免将背景停止错算到拒绝包。
- 只停止本 runner 自建的 localhost 假云端，确认 listener 不可用后，A signed command 仍 ACK→RESULT，随后采集3个新鲜 STATUS 的约1Hz间隔；不操作现有服务。
- 每次启动记录配置文件 SHA；记录 A/C 的完整协议样本到 `protocol-samples.json`，用于 core 合同对照；保留公开授权表、replay状态和 core事件原始文件，测试私钥结束后删除。

当前适配版仅脚本自测通过，尚未收到统一 binary ready 通知；三进程实际联调仍全部待运行。此前 source-freeze 和 adapted 快照保留，最新 ready 快照另存 `source-freeze-ready.json`。


## 首轮真实宿主进程结果与修正

四个统一 none 二进制与 ready 源码 hash 在启动前匹配，结束后稳定。test-only core 的临时 TrustedKeys 标识、真实 TLS1.3 与 Ed25519 F4 challenge/auth/auth_ok 通过；正式 core 对非 root 临时信任文件返回 rc2 并点明 root 授权路径守卫。A seq42/uint64>2^53、初始安全负例、重复/重放、Unknown、直接看门狗、无效 ESTOP 双计数零增量、非法帧、C 本地权威和改签负例等实跑通过。完整命令/退出码/原始帧/日志/syscall/计数在 [run-001](证据/M2/fake-clients/run-001/)，首轮失败不覆盖。

首个失败是 C 正向命令回 ECOMMAND_REJECTED：先前第三个 unconfirmed mock 的 Unknown 停止已经使全部能力进入 `available=false, reason=stop_unknown`。这符合安全设计，属于脚本场景未隔离。现将正常运动 fixture 三实例全部设为 confirmed，将单 pending 满载/Unknown 停止用例安排在独立重启的 rt/core 配置中、置于正常 A/C 场景之后。C 失败后的 A finally 恢复、trace 仅匹配实际 open/openat/openat2/AF_CAN 也已修正。

原 trace 失败实际是 `newfstatat` 元数据查询。离线聚焦重分类确认四份日志物理 open/AF_CAN 均0，元数据查询计数2/2/2/6；不将原失败改写为通过，证据见 `run-001-focused-triage.json`。原 RT shutdown rc3（retained safety=3）同样保留；清理已改成 rt 先停、core 保持接收安全 journal，尚未复跑证明 rc0。

全部子进程、A心跳线程、假云端线程均退出；临时 Ed25519/TLS 私钥已删除。首轮两个 localhost listener 端口43393/53827事后 connect errno111。没有真实 HAL 打开或 AF_CAN，不把 fstat 当成硬件访问。

三项 lower-level 覆盖精确路径已写 HANDOFF：core_security 的 TestAdmission Clock DI、TestPersistenceAndResults 矛盾结果/Unknown，以及 rt_pipeline 的 `normal64_ring_really_full_still_performs_p1_before_rt_step`。共同 suite 原始证据 `integration/final-none-ctest.log` core134checks0fail、全27/27；不把它们计为本 runner 进程场景通过。

## 第二轮宿主 mock 结果

按 HANDOFF 精确命令实跑 [run-002](证据/M2/fake-clients/run-002/REVIEW.md)：runner rc2，27 passed、0 failed、3 pending、177 assertions。A/C、F4、拒绝计数、30s 心跳、1Hz、core 重启高水位和隔离 Unknown 详见逐项断言与复核。真实生产 core 拒绝非 root 临时授权文件；正向仍是注入临时 TrustedKeys 的 test-only fixture，不证明正式 root:km3 正向信任链。

主 RT 和单 pending RT 均 rc3，分别报告未送达 safety=3/8；isolated RT rc0。所有子进程和两端口已退出，临时私钥已删除，公开 fixture 目录仍保留。三项 runner pending 经 integration owner 核对并由 v2 单元日志分层标记 covered_by_unit；原始 runner 统计不变，不计为进程场景通过。

## 第三轮关闭 ACK 复核

[run-003](证据/M2/fake-clients/run-003/REVIEW.md) 使用 v3 冻结二进制：27 passed、0 failed、3 pending、176 assertions，runner rc2；三项 pending 由 v3 单元测试分层覆盖，不计进程通过。三个 RT 进程实际均 rc0 且无 retained 日志，core safety journal 和独立清理检查已保存；单独的真实 core+IPC 确定性测试验证 durable ACK 13.658ms，预算200ms。run-001/002 原始结果保留。

## Python protobuf 兼容修正

root 的隔离环境基线 `python3 -I -m unittest discover -s tools/tests -p 'test_*.py' -v` 记录了系统 protobuf 3.12.4 缺少 `GetMessageClass` 的4个错误，原日志保留于 `证据/M2/independent/tools-python.log`。动态 descriptor loader 现优先使用 `GetMessageClass`，在旧版本使用 `MessageFactory(pool).GetPrototype`；新增 IPC descriptor 的编码/解码测试，协议结构与原断言不变。

修正后隔离环境 protobuf 3.12.4 全部66项 rc0；普通环境 protobuf 7.36.2 客户端12项 rc0。命令、完整日志、环境路径及修正后独立脚本 hash 在 [python-compat-001](证据/M2/fake-clients/python-compat-001/source-manifest.json)；run-003 使用修正前脚本，其原有证据不变。修正后的完整进程复跑由 root 独立执行。
