# L7P 爬绳器驱动契约

## 能力与边界

冻结 `IDriver` 四入口。`Climb` 表达米每秒与 `Up`/`Down`，`StopClimb` 转专用停止请求；零速度的 `Climb` 直接拒绝，必须用停止入口。只有 `SpeedMps` 与 `Enabled` 带 target/measured 有效位；转矩百分比不冒充 `CurrentA`，编码器计数不冒充位置。反馈能力只在[手册目录](../../../docs/硬件手册/L7P/README.md)声明一次（`readback`）。

型号参数逐项显式给出：实例、站号、每电机转米数、Up 符号、rpm 上限、常开 SRV-ON 的 DI 下标、速度限值、样本年龄、轮询间隔、抱闸释放余量、两个速度容差。共 12 键，没有现场默认值，缺一项就 `EInvalidConfig`。停止策略批准**不在这 12 键里**：型号文件写 `stop_policy_approved` 按未知键拒绝，整机只认实例配置，台架只认命令行开关。站号 1…127，串口只接受手册码表内的波特率与 8N1/8N2，读超时 1…1000 ms。

## 不变量与可证伪判据

| 命题 | 行为/独立判据 | 证据 |
| --- | --- | --- |
| 没有全部前提就不能发非零目标 | 逐项 FC03 读 模式=1、内部速度=1、方向来源=0、`P05.06<=2`、`DO3=3`、唯一常开 SRV-ON、物理该 DI 低、无 INTSPD 选择功能、无报警且 RDY 且不 RUN | 错误模式/重复 DI/物理高/INTSPD 用例零 FC06 |
| 使能前先清目标，完成由反馈判定 | 先速度 0 → 保留其它位只置 SRV-ON 位 → 等 `P04.38` + 配置余量 → 再核 RDY/有效使能/无故障/**DO3 已释放** → 非零目标 → 新样本 | 四种 sign/direction 组合的固定 100 rpm 数学样例；`start_requires_brake_off_output_before_target` 断言 DO3 不释放时零非零目标写入 |
| 运行中同向调速不重走使能流程 | 已确认在转且方向一致时，只写 `P03.04` 一次并回读确认；不写零、不重发 SRV-ON、不预检 | 同向调速用例断言目标只被写一次、虚拟输入位零写入 |
| 运行中换向必须拒绝 | 反馈显示在转且符号与旧目标不同即 `ECommandRejected`，不产生任何总线写 | 换向拒绝用例，写前零帧 |
| FC06 回显不能充当机械完成 | `Climb` 须有效 SRV-ON、RDY、RUN、DO3、速度符号正确且在容差内；停止须低速、RUN=0、DO3=0、有效 SRV-ON 无效；都要完整新样本且未过期 | 单条负向 speed/RUN/DO3 用例，Unknown 与 Confirmed 分开 |
| 确认不跨绝对 deadline | 每次调用复核单调绝对预算，最后一个反馈返回后再复核；普通事务预留 HAL 单次 timeout；过期的停止仍只写一次目标 0 | 过期停止与未到达停止用例 |
| 所有票据都有可交付终态 | 4 个普通票据准入 + 独立 1 个停止槽 + 32 事件环（每票最多 Accepted/Sent/终态 3 条）；终态出队才回收准入 | 队满时停止、重复停止同票据、取消与已发 Unknown |
| 无通信不等于 0 | CRC/地址/长度/异常/timeout 撤销当前 Valid，保留原 `sample_seq` 与 last-good；没有样本是 `Missing` 且有效位为 0 | 错误后的 last-good 与 `ValidateSnapshot` |
| 未知不等于已停 | 采样或传输失败只把快照置 `Missing`，不改写"已确认在转"的记忆；运行状态只由新的有效样本重新判定 | `sample_failure_does_not_claim_stopped` |
| 写结果不明之后仍要能撤使能 | 使能位写失败，或停止途中有写失败时，锁存"清 SRV-ON"意图：空闲周期先读 `P00.26`、再只清 SRV-ON 位，写成功才解锁（上限 8 个周期）；锁存期间普通命令一律 `EDeviceBusy` | `ambiguous_srv_on_write_leaves_latched_disable_that_clears_bit` |
| 同向连发只留最后一条 | 队列里尚未开工的同向普通命令被新命令逐票替换，报 `Failed/ECommandRejected`；已发出的那条按原票据结算，不重写 | `queued_same_direction_speed_changes_are_replaced` |
| 台架缺开关时一条写帧都不发 | 缺 `--allow-motion` 或 `--stop-policy-approved` 时，菜单 3/4/5 与退出路径都不调 `RequestStop`，整场只有 FC03 | `test_l7p_bench` 只读会话与单开关会话的 FC06 计数为 0 |
| 一轮 Tick 不会放大成多次串口事务 | host 调过 `Tick` 之后每轮只放一帧：`Tick` 只补帧额，`PollResult` 扣额；不调 `Tick` 的台架/单测按原口径不限速 | `host_tick_bounds_bus_frames_per_cycle` 与台架 `bench_poll_result_blocks_at_most_one_transaction` |
| 锁存期间已排队的普通命令一并撤销 | 落过"清 SRV-ON"意图后，队列里未开工的普通命令逐票 `Failed/ECommandRejected` 并清空，不再等队列为空 | `latched_safety_disable_drops_already_queued_commands` |
| 停止跨 deadline 也写完清 SRV-ON | 逾期只决定结论：正卡在"读虚拟输入/写撤使能"两步时照旧走完该步再报 `Unknown`，不直接收尾 | `stop_crossing_deadline_never_skips_disable_write` 逐毫秒扫 12 个预算 |

## 状态、队列与事件

`Submit` 成功只入队并产生 `Accepted`，拒绝没有票据。`PollResult` 先交付已有事件；队空时推进至多一个同步 HAL 事务，没有新事件返回 `ENotFound`；owner 必须周期性调用，空事件不等于执行完毕。`Sent` 在首次可能产生副作用的写入前产生。没发写入的确定拒绝是 `Failed`；任何已发或可能已发的失败与确认过期为 `Unknown`。合法 Modbus 异常不当正常数据，也不擅自重试。只有完整新反馈满足条件才 `Confirmed/FeedbackReached`，从不以 `WriteAck` 完成。

`RequestStop` 在普通队列满时仍锁存，取消排队的普通动作并逐票 `Failed`，已发动作逐票 `Unknown`；同一 pending 停止复用票据。它优先于普通动作，但不抢占正在执行的 HAL 事务。过期的停止仍先尝试零速写一次；**若此时还没走到断使能，在通信仍可信时再补一次只清 SRV-ON 位的写入，然后才输出 `Unknown`**——不能因为速度读不回来就把伺服留在使能态（与简易机 `climber.cpp`「实际速度 READ 不能阻塞 SRV-OFF」一致）。减速窗口不是固定 2 s，而是 `min(2 s, 票据预算 − 200 ms 收尾预留)`，且不少于一帧读速度的 40 ms：整机给停止的预算只有 500 ms，若把减速等到预算尽头，清位与撤使能就会在票据过期后才发生。**停止路径的轮询间隔固定 20 ms（与简易机 `stop_poll_period` 一致），不跟 `poll_interval_us` 走**——减速检测和"连续两个样本"的间隔都按它算，否则把空闲刷新调慢就把停车确认一起拖慢。仍然不假称已失能或已落抱闸。没有已批准停止策略的配置不可用。

停止序列：目标 0 → 速度读回低于阈值 → 核对 SRV-ON 的 DI 功能码 → 核对 `DO3` 映射 → 核对物理该 DI 为低 → 读回并保留其它虚拟输入位 → 只清 SRV-ON 位 → 完整反馈核对速度/RUN/DO3/有效 SRV-ON 无效。**若确认预算在速度阶段就过期，跳过中间四项证明，直接补一次只清 SRV-ON 位的写入并报 `Unknown`**：撤使能优先于把速度证清楚。**若逾期正好落在最后两步（已在读虚拟输入或已在写撤使能）上，则不打散当前步骤，把这一写走完再按 `Unknown` 结算**——票据逾期只决定结论，不决定要不要收尾。上述两条补写都**以通信仍可信、HAL 仍允许事务为前提**：读回失败已经把 HAL 判成 poison 时不再承诺补写（见下节末段），此时终态只能是 `Unknown`，不得声明已失能或已抱闸。有效 SRV-ON 按手册 191 页取物理与虚拟的异或，物理该位为高会把有效输入翻成无效，所以清位前要先证物理低；故障只认驱动器自报的报警码与 ERR 位，不拿输入电平判故障。不解除其它 DI、不清错、不复位、不写持久参数。该策略不等价外部急停电路，`DO3` 始终不是机械抱闸证明。

非零速度写入或使能之后失败不会自动重发同一条写、不会反转、不会发送隐式 cleanup；**唯一例外是"撤使能"**：使能位写失败或停止途中写失败时锁存一条清 SRV-ON 的意图，空闲周期补写（读 `P00.26` → 只清 SRV-ON 位），写成功即解锁，8 个周期仍未成功就停手并把状态留在 `Unknown`。这条例外之所以开，是因为"写结果不明"之后必须还能把伺服停下来；它只作用于使能位，不重写目标转速、不重发参数、不写持久量。调用者看到 `Unknown` 仍须走既有停止/人工诊断流程。Serial HAL 因 timeout/CRC/地址失配 poison 后，后续事务一律拒绝；不得靠 Close/Open 或新建 Client 绕开迟到报文边界——**poison 之后驱动自己补写也会被 HAL 拒绝，此时只剩现场硬件安全链与断电伺服**。

## 快照与时间

构造器、`ReadSnapshot`、析构零 I/O；`PollResult` 按状态做读或写。初始已知实例是 `Missing`、无测量位、`sample_seq=0`。完整反馈后序号递增，保留原始厂商报警码。报警或 ERR 位使 `Fault`；通信失败是 `Missing`；有效样本年龄超过 `max_age_ms` 为 `Stale`。`ReadSnapshot` 不做 I/O，只对保存样本保守估龄。`Enabled` 字段是有效 SRV-ON 输入，不是机械使能状态的证明。

本机第一项读请求前记 `sample_mono_us`，最后应答后记 `received_mono_us`；设备没有内部采样时钟，声明为 `HostReceive` 时窗来源。周期反馈由四次 FC03 组成（`P0B.03..05`、`P0B.17..18`、`P00.26`、`P0B.35..36`），仍不是设备原子快照。停止容差允许非零微小 rpm 时，快照保留实际速度，不填 0 去骗 host 的精确 0 判据。

## RT 可达性

| 入口 | RT 允许 | 原因 |
| --- | --- | --- |
| 构造/Registration/factory | 否 | 非 RT 配置/工厂上下文；factory 会读型号参数文件 |
| Submit/RequestStop | 否 | 单一非 RT owner，队列与时间推进共享 |
| PollResult/Modbus Client | 否 | HAL 可分配 vector 并在 timeout 内等待 |
| ReadSnapshot | 否 | 与非 RT owner 串行，不承诺并发 RT 读取 |
| 析构 | 否 | 仅资源对象生命周期；绝不隐式停止/复位/持久写 |

无新增实时入口、mutex、后台线程或第三方依赖。每次 `PollResult` 最多一个 HAL 请求，等待上界由 HAL 读超时决定；owner 调度间隔、共享线占用与整个物理停止时延都待单独验收。`9600 8N1` 下一次单字读约 16 ms、三字块读约 20 ms，因此台架把轮询间隔默认放在 100 ms 量级。

### 时序与阻塞预算

`PollResult` 是唯一推进总线的地方：v3 边界的 `Tick` 明确禁止 I/O，所以同步串口事务只能落在 `PollResult` 里——这是边界的既有属性，不是驱动选择。下面是按帧换算的口径（`9600 8N1`，一帧 8 字节请求 + 11 字节应答约 16.7 ms；2026-11-19 真机实测**单笔往返 24.8–25.1 ms**，含伺服转向时间与 200 µs 换向余量，下面按 16.7 ms 保守换算）：

| 场景 | 帧数 | 换算 |
| --- | --- | --- |
| 预检（18 项 FC03） | 18 | ≈ 300 ms |
| 启动到目标转速 | 4~6 + 抱闸等待 | 抱闸等待由 `P04.38` 决定，不占总线 |
| 正常停车（清零→减速→四项证明→撤使能→两样本） | 15 | ≈ 250 ms |
| 停车帧数上界（判据） | ≤ 20 | ≤ 334 ms，仍在 500 ms 票据预算内 |

一轮 `DriverHost::Tick` 里 `Drain` 最多轮询 `3 × (kMaxDriverPending + 1) = 771` 次（`kMaxDriverPending = 256`）。不封顶时每次轮询都可能打一帧，等于把一轮 Tick 变成几百次同步事务；驱动自己封顶：`Tick` 只补帧额（不做 I/O、不分配、不等待），`PollResult` 扣额，**每轮至多一帧**，与队列容量无关。

残余与归属：单个事务仍可能在公共边界线程里阻塞"一次读超时（默认 100 ms）+ 一帧"。彻底解法是串口由独立工作线程独占（对标抬降的 `IDelegatedLiftEndpoint`，**串口侧目前没有对应机制**），属 T00。台架 `bench_poll_result_blocks_at_most_one_transaction` 断言"连续 200 次轮询至多一帧、单次调用 ≤ 50 ms"；PTY 不模拟波特率，线速一律按上表换算。

真机实测（集成配置、`poll_interval_us = 100000`、8 s）：实时环 `overrun=17 / late=1 / max_late=17.1 ms` 全部发生在启动阶段，1 s 之后不再增长——边界线程被按住 25 ms 不会传染 1 ms 实时环，代价落在命令派发与事件派发延迟上（最坏一次读超时 100 ms，仍在 500 ms 票据预算内）。

## 整机接入所需的改动

### 已在本任务内完成（驱动侧，形态与 `x6_plus` 一致）

| 文件 | 改动 | 理由 |
| --- | --- | --- |
| `device/drivers/l7p/registration.json` | **删除** | 物理型号带描述文件会被 `tools/check-drivers.sh` 拒绝（`physical model requires reviewed M13 offline helper`）：`software_only` 的例外白名单只有 `pmp4010`、`p65max_s` |
| `device/CMakeLists.txt` | 硬件驱动标记区加**裸** `add_subdirectory(drivers/l7p)` | 型号需从本文件可达（`check-drivers.sh` 第 (c) 条）；可达性识别器只认裸调用或 `TARGET` 守卫，`if(EXISTS ...)` 会被判成"没挂进 build" |
| `driver/l7p_driver.cpp` 的 `Registration()` | `software_only` 由 `true` 改为 `false` | host 要求物理总线只能绑非 `software_only` 型号（`driver_host.cpp:151`），否则 `EInvalidConfig`；`true` 还会把能力上报成 `source="mock"` |

**不需要**改 `device/cmake/Km3DriverRegistry.cmake`：删掉描述文件后 l7p 不经过注册表聚合，白名单与它无关。

### 仍需框架/部署侧处理

| 项 | 内容 | 影响 |
| --- | --- | --- |
| `device/config/device.json` | 增加 `instances[]` 条目：`model=l7p`、`bus=rs485-1`、`address=2`、`limits`、`stop_policy_approved`、`max_age_ms` | 站号、限值、时效与停止批准只认这里 |
| `HostTransportFactory` | **已落地**：`ProductionLiftRuntime::CreateSerial` 按端点构造 `SerialRs485Device`，方向档位取端点的 `direction_mode`，并把 `direction_mode` 纳入逐字段核对 | 端点声明与传入值不一致即 `EInvalidConfig`；厂房/整机都走这一条 |
| `SerialDirectionMode`（共享 HAL） | **已落地**：新增 `TransceiverAuto`（方向交给板载收发器自动换向）。该取值下 `Open()` 用 `TIOCGRS485` 读、必要时 `TIOCSRS485{flags=0}` **显式关掉内核 485 状态机并回读核对**，`WriteAndDrain()` 不查 `SER_TEMT`；默认值仍为 `KernelRs485`。配置用 `bus.rs485[*].direction_mode = "transceiver_auto"` 显式选档 | 只"不设"`TIOCSRS485` 不够：任何一次 `KernelRs485` 打开都会把 `SER_RS485_ENABLED` 留在 tty 上（实测 `flags=0x3`），此后新档位首帧就超时、直到重启。清掉后真机 50/50 帧通过（每帧约 25 ms） |
| `rs485-1` 波特率 | 现值 `115200`，L7P 是 `9600` | 同一条半双工线不允许两种串口参数；不解决就不要启用整机 l7p 实例 |
| 停止预算与收尾时序 | `runtime_pipeline.cpp` 给停止的票据是 500 ms（385/547/996 行）。驱动侧已把减速窗口压到 `预算 − 200 ms`，能在预算内落到"清 SRV-ON"；但**"上位机何时收到未确认结果"与"工作线程何时完成已授权的安全收尾"是两条时间线**，需要 T00 明确并保留急停与锁存守卫 | 不明确就会出现"host 已判超时、worker 还在收尾"的双重叙事；台架的长票据不能代入整机 |
| 通信 poisoned 的恢复通道 | `device/include/km3/drivers/modbus_rtu.hpp:49` 对 timeout/CRC/地址/长度错误把会话永久 poison，没有复位入口；驱动侧补写撤使能也会被直接拒绝 | 一次 CRC 错、FC06 丢回显、拔线三者后果不同，不能用同一个"重试成功"代替；需要串口工作线程撤普通命令、锁存状态不明、重建链路并排除迟到应答，恢复后只接受独立授权的停止 |
| 独占传输 | 抬降（`pmp4010`）由边界线程独占、故障隔离；l7p 现在依赖 host 注入的 `IRs485Device` + 共享 `modbus::Client`，没有"撤销在途命令"的能力。驱动侧已把每轮 Tick 压到一帧，但**单帧仍阻塞边界线程一次读超时**；要对齐抬降需要 `IDelegatedSerialEndpoint`（串口侧目前没有，`host_extensions.hpp` 只有抬降的 CAN 版本） | 与抬降对齐属于框架侧改造，驱动接口不变 |
| 上位机「清除故障」通道 | 需要 `Operation` 新增值、`StopPredicateFieldsForOperations` 认识它、`EmergencyClearReady` 允许故障态下定向清除；驱动侧再加写 `P00.25=0x1111` 的实现 | 现状是报警后整机 clear 恒被拒，只能断电伺服。契约变更与顺序见交付报告第 12 节 |

`device.json` 的 `instances[]` 条目样例（`limits` 的两个键都要有，`completion_basis` 只能是 `feedback_reached` / `write_ack` / `unconfirmed`；本驱动靠反馈确认，必须用第一个）：

```json
{
  "instance_id": 2,
  "runtime_id": "climb.main",
  "inventory_id": "climb-main-1",
  "model": "l7p",
  "bus": "rs485-1",
  "address": 2,
  "max_age_ms": 500,
  "stop_policy_approved": true,
  "completion_basis": "feedback_reached",
  "limits": { "max_percent": 100, "max_climb_speed_mps": 30.0 }
}
```

`address` 是 Modbus 站号，和 `instance_id`、`limits`、`max_age_ms` 一样以实例配置为准，会覆盖型号文件里的同名字段（型号文件仍要求 12 键齐全，只是这几项随后被覆盖）。
