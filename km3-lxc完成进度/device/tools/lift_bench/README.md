# 统一电机台架 C++ 库与独立 owner


独立构建本目录现在同时生成 `libkm3_lift_bench.so`（AB/LYS）、
`km3-lift-can-helper` 和子目录中的 `libkm3_ts5009_bench.so`（TS/SocketCAN）。
两DSO保持独立依赖与生命周期；TS-only不会加载AB/SDK/libusb。
设备根工程通过target guard复用TS目标，不重复add。独立台架的
`KM3_BENCH_SANITIZER`明确传播到TS PIC DSO及其独立测试源码；根工程沿用全局sanitizer。
LYS定义、multi OBJECT注入和既有AB ABI保持原语义；B debug/host-step能力也随完整包保留。

统一前端默认为三型号总表，旧双轴仅 `--legacy-dual`；原生AB/TS各自owner并存，
不把TS伪装为AB型号。TS ABI11导出及安全边界见邻目录说明。
完整交付/迁移使用 [唯一打包管线](../../../tools/testing/lift-bench-delivery/README.md)。

统一 Python 台架是默认入口；`tools/lift_bench/run.sh --rust` 可显式使用同一原生库的 A/B 台架。TS5009 使用统一台架。

## B 手动调试策略（启动冻结）

独立 `debug_policy_c.h` 提供 `KM3_LIFT_B_DEBUG_POLICY_ABI=1`，输入与有效读回均16字节。
`km3_lift_multi_create_with_b_debug_policy(config, timeout_ms, discovery, initial, policy)`
在建立owner前校验完整size/version/reserved与b_debug 0/1；discovery可空，非空时沿既有
同连接接管、接电集合和发现结果核验。`km3_lift_multi_b_debug_policy` 只读不可变策略，
没有运行中setter。Config/Snapshot/Diagnostics/Multi旧C ABI布局和旧factory语义不变。

只有显式 `b_debug=1` 把各B Controller Config的 `software_position_limits_enabled`、
`host_torque_limit_enabled` 冻结为false；两项driver默认true，A不读该策略。
软件角度比较显式跳过，协议ToMotor编码±12.5rad及有限性仍校验。
统一 `TorqueAllowed` 显式跳过主机 `torque_limit_nm` 预算比较（预测与反馈实测、特殊操作、
稳定观察、调参、最终准入、携带），仍拒绝非有限值，不把预算换成100N·m或伪无限值。
协议Kp/Kd范围与量化非零、扭矩缓存的合法配置、故障/新鲜度/单owner/取消/特殊事务/静止与
Stop/Close其余条件继续执行。调试策略不持久化，不接到生产默认启动。

Python `--debug` 自动多机入口，`k`输入Kp,Kd并逐台保留已有扭矩缓存；普通入口保留原三元组。
只用既有目标/反馈手动比较，不新增精度日志。调用链：CLI冻结模式→MultiBackend专用factory
→MultiRuntime为各B构造Config→Review/SetTarget/Prepare/Validate/Carry/Observe等原生准入。
界面在拥有backend后读回policy，失败保留owner并锁止新控制，供既有关闭流程回收。
定向测试见 driver `bench_debug_*`、runtime `b_debug_policy_*` 和
`tools/lift_bench/tests/test_debug_mode.py`；本地mock证明不代表硬件验收。

## 调试会话内的 B 运动模式

`b_motion_mode_c.h` 是独立 additive ABI1：Member24、Request160、State104字节，
size/version/reserved均校验，既有 Config/快照/工厂POD不扩张。只有显式debug runtime
接受 `km3_lift_multi_set_b_motion_mode`；普通runtime拒绝。每次请求冻结1..6个B ID及
各台完整mode/speed/max_step，空组、重复ID、非法参数整体拒绝；查询只复制owner缓存。
新调试前端在创建句柄前要求新marker与接口，旧库明确拒绝而非降级。

模式0为原生最终位置，模式1为最早主机步进。每台启动默认0，不持久化；步进速度/步幅
初值取Controller现有max_speed/max_step（默认0.1rad/s、0.001rad）。API用关节度/s与
每帧度，不借用旧review.speed。后端仍检查原max_speed_rad_s上界及编码最小步幅，
参数有限且转换后须非零。模式、参数、已准入reference、final_goal、reference_complete、
arrival及本次pending/result/completion/generation使用独立同一owner缓存。
`final_reference_tx_us`记录本次最终参考首次不可撤回准入时间，重复最终HOLD不刷新；
新目标、Stop、Anchor与坐标/特殊流程撤销该时间，HAL失败仍保留Unknown。
精度显示要求普通严格匹配反馈晚于该最终时间，禁止中间小步反馈冒充最终反馈。

切换与调参排进B owner：先撤旧generation审阅，拒绝运动/队列冲突；owner检查**全部B**
的真实特殊事务、捕获、准备和stop，允许排空普通HOLD的短pending。共同Prepare后、
任何Admit前，撤销全部本轮候选，继续排空在途普通回复；不再补发HOLD把边界拖住。
成员全部校验后，在同一锁与generation下原子应用和发布；失败全部保留原值。
队列从接纳起绝对150ms届满即终止，含Pump背压期间；永久通信失败为Unknown，
Stop/Esc/退出撤销旧代次，失败或Unknown均不重试。切换不IO、不Anchor、不改目标，
也不发送FC/FD。已准入HOLD参考保留；下一次新目标才采用新模式。

步进Prepare/Cancel恢复参考、余量和控制阶段；Carry仅复用已准入参考。
有限预算和量化公式见driver CONTRACT“显式台架调试的主机步进模式”：
参考周期数按量化最坏推进计算，观察预算按 `ticks*max(period,reply_timeout)+原反馈余量`，
最多一小时，越界拒绝；不把参考完成、参考ETA或中间匹配当作最终物理到位。
旧NativePositionState.target_sent仍表示最终目标准入，日志control_mode随实际模式写
native_position/host_step，并记录reference、reference_complete、真实模式配置终态。

本机定向验证：driver的debug_step_*、multi_runtime的b_motion_mode_*、multi_p65的
host_step_carry_*及Python test_debug_motion_mode。它们使用host DSO与mock，不是现场运动验收。

## M29 原生位置

B统一直接量化最终Pcmd，周期重复同目标、Vcmd=0，Kp/Kd/Tff和扭矩预算保持用户配置。
Review/Execute/最后准入均校验完整最终线值预测扭矩，超限明确拒绝、不缩步。
协议没有位置速度profile，B旧speed参数仅保留兼容输入，review_speed/review_seconds为0，
日志单位明确not_applicable_native_position，不将距离/主机速度当作ETA。

独立marker `km3_lift_bench_native_position_abi_version=1`；新增single/multi的
`create_native_position(config, arrival_timeout_ms)`、`native_position(..., out)`。
到位观察上界默认30000ms、合法1000..600000；旧create也采用原生位置和30秒上界。
NativePositionState ABI1为104字节，由owner发布配置/目标/预测/拒绝原因/发送与到位缓存；
query只持既有缓存锁、不访问Controller或设备。旧ABI2/Multi1和全部旧POD布局不变。
已发目标不等于到位：新匹配反馈须在量化最终目标容差内并为零邻码，再累计既有稳定窗。
Stop仍持续反馈位置HOLD；FC/FD/EF匹配、超时、取消与实测保护全部保留。

## M28 显式轨迹与改号

新增独立Profile/NodeId/TrajectoryLimit ABI1，不改变ABI2、Multi1、linear1、fault1的既有POD。接口、精确尺寸和阶段见 `lift_bench_c.h` / `multi_bench_c.h`。A轨迹默认50mm/s²、梯形6086=0，只在实际Execute下载；`set_profile`为每台独立的主机队列action18，撤销旧审阅。当前有效值与冻结审阅分别查询，不将旧审阅显示套上新参数。25mm/s的名义两端斜坡各0.5秒，短行程仍可能是三角轨迹。

A机械设零两次静止检查采用显式的最大0.001mm物理死区，同时限制在到位容差的1/10内；速度仍须原始0、校准须一致。其余危险动作严格计数守卫保留，零结果、失能PP及持久性真值不放宽。

`configure_node_id`只支持A，独立action19。确认页须明确只连接此电机、旧/新ID及保存全部参数后果；拒绝无效、同号或已知工作集占用地址。提交单次200C:02后任一成功或未知结果均冻结旧会话普通控制，不自动重试、重开、切地址或重启；观察、停止、失能和退出仍可用。终态phase2仅证明RAM新ID读回和保存ACK；1010能力读值不证明持久完成，`reboot_verified`始终0，须操作者单独上电并重新发现验收。

正常PP终点减速由6084决定；显式x/空格快停则受605A选择6084/6085。本轮仅在Review读取605A/6085记日志，不写其策略或减速度，不承诺所有Stop均0.5秒。

B的TrajectoryLimit为纯只读worker缓存。`requested_predicted_nm/applied_predicted_nm`是最近已准入普通控制候选的预测需求，不是实测转矩；A的applicable为0。查询没有Controller调用或IO。原始operations/data同步记录同名字段，计数/最近限制时间可跨本次目标或Stop保留。

## M18 取消反馈超速保护

用户已要求通用关闭 P65 反馈速度保护：`feedback_speed_guard_enabled=false` 为默认值。
B 实测速度即使超过 `max_speed_rad_s` 也不因此触发停机；实测速完整上报。
`max_speed_rad_s` 不提供原生位置限速，旧速度/步长参数只保留配置兼容。故障、扭矩、超时、
MSGID、限位、取消与设零前静止要求继续生效，生产 `runtime_enabled=false` 不自动打开。

B 每条 `data.jsonl`/`operations.jsonl` 从本次 worker 的实际 State 记录
`feedback_speed_guard_enabled`（JSON布尔）和 `feedback_velocity_rad_s`（实测rad/s）。
日志值来自 Controller Snapshot，不以固定常量冒充运行状态；A 不添加这些P65字段。
三个 POD 布局 Config1704/Snapshot200/Diagnostics120 不变，未新增UI诊断接口字段。
`true` 仅为显式诊断/回归配置，保留旧保护语义；工具默认不启用。

## M17 特殊帧状态观测

P65 默认 `SpecialReplyPolicy::StateObservation`。经用户授权，此策略适用于各台设备、
空载、带载及生产控制，不设设备/端口白名单；生产 `runtime_enabled=false` 保持关闭，
不会因兼容策略自动启用。FC/FD 在既定接收窗口内采纳同关节安全状态后可继续流程；
非匹配 MSGID 只表明状态观测，特殊命令结果保留 `Unknown`，不能称为 ACK。
普通角度控制仍要求严格 MSGID 匹配；超时、轨迹速度、扭矩、限位与隔离约束保持有效（反馈超速见M18），
EF 机械零点不使用此兼容策略。默认 Kp=3/Kd=1 不变。

独立只读 `km3_lift_bench_diagnostics` 使用 `Km3LiftDiagnostics` ABI 1（120字节），
输入 `size=120,abi_version=1`，非法参数返回1001且不修改输出。它只复制轴 worker
已发布的互斥缓存，不读取 Controller、不排队、不发帧。A 的 `applicable=0`，
P65字段为零。控制 ABI 2 Config1704/Snapshot200 不变，返回0仍只表示请求准入。

诊断与每条 B `data.jsonl`/`operations.jsonl` 记录策略、最近线帧 phase、独立
`special_command/special_phase`、`capture_disable_phase`、最新RX来源及最近特殊观测
来源/MID/单调接收时刻/累计计数。特殊观测统计仅记录兼容采纳的非匹配特殊回包，
可能属于更早的特殊命令；不是该命令的因果 ACK。普通匹配回包不会覆盖特殊 Unknown。
`matched_reply_count/mono_us` 仅计成功匹配的普通 Control，`sample_seq` 计已采纳状态。
`disable_admitted` 是 FD 准入屏障，不是机械失能确认；无后续 TX 须结合帧日志核验。
枚举值和完整布局见 `lift_bench_c.h`；TUI B 主屏与详情分别显示“状态观测”和独立命令结果。

## M15 当前入口

本台使用用户明确配置的一张 USBCANFD-2。包根 `fixed-fd2-port.conf` 指定 USB
物理位置，启动器传给原生 helper；该模式不查询唯一序号或 BoardInfo，实际通道数
显示未知，能力来源单独标为人工配置。唯一候选、实际句柄、物理租约、共享 SDK
及两通道初始化守卫仍有效。未显式配置该模式时，通用 HAL 保持原严格查询规则。

独立 Discovery ABI 1 不改变控制 ABI 2 的 1704/200 字节布局。默认界面使用新增的
`km3_lift_discovery_create_auto_fd`：操作者已保证负载可靠承托、关节静止，worker
在两个通道均打开后立即向 B 发一次全六槽失能 FD（即使已有反馈），随后收集反馈，
不进入二次确认阶段；一次发现会话只准入一次 FD，失败或超时不重发。重新发现创建
新会话，可使用新 MSGID 再发一次。客户端须检查该符号存在，不能静默回退旧入口。
旧 `km3_lift_discovery_create` 保留被动观察，以及无反馈后显式双确认的原行为。
A 仍只读扫描 `1000:00`，上限 8 秒；发现不自动使能、运动或发 EF。多个
候选必须选择，超时目标在同一工具进程的发现与控制会话间共用隔离，不能换客户端重试。
`probe_sent/tx_b` 只证明发送已准入，传输失败、取消或未匹配回复保留未知结果；只有
同关节、非零且精确匹配探测 MSGID 的安全失能状态才能置 `disable_confirmed`。
资源关闭和界面 USB 稳定等待规则保持有效，不能根据扫描完成抢开下一会话。

新增 B 轴双确认 action 14：一次失能采集后，只有发送后软件接收到新增、安全的
失能状态，才走既有使能守卫。MSGID0仍是状态观察，FD结果不冒充因果确认。停止
取消尚未准入的后续动作；已准入或在途请求无法撤回。603F保留历史值，A轴当前故障
由实时 Fault/FaultReaction 状态判断。

A 轴活动告警由实时 `6041.Warning && 1001 != 0` 联合判断；Fault 仍独立阻断动作。
`1001` 为只读原始分类寄存器，`603F` 为最后错误；手动复位确认失能、无 Fault、
无活动告警后可成功，不要求二者归零、不写只读对象、不清通信隔离、不自动使能。
M26 实机曾读到 `6041=0x02E0/1001=17/603F=0x2312`，一次复位后为
`6041=0x0260/1001=17/603F=0`；仅凭保留的 `1001=17` 不能宣称告警仍活动。

普通 A 轴位置 Review/Execute（包括执行前审阅锚点漂移）使用台架内部物理静止死区，
有效值为 `min(0.001 mm, position_tolerance_mm / 10)`。它是主机准入策略，不宣称设备
没有微动；按两次新鲜采样的同一实时 `608F/6091/mm_per_rev` 比例换算，仍要求两次
`606C=0`、无在途运动，并保留报警、超时、模式、偏置及软限位守卫。默认比例下允许
32 counts、拒绝 33 counts；比例变化后重新按毫米计算。机械/软件设零、复位、使能、
比例与范围设置保留原 1 count 静止门槛。原生配置默认不启用物理死区，只有台架构造
显式启用，不改变生产开关或 C ABI。

本地准入拒绝仍返回失败并失效审阅票据、保留主机告警，但保留已成功采样的在线状态；
真实 SDO/Send 失败、隔离或 RX 洪泛忙继续使观测失效，不依据相同错误码推断成功通信。
`operations.jsonl` 增加 `stationary_samples`、有符号原始 `stationary_delta_counts` 和
`stationary_deadband_mm`；死区为 0 表示使用严格 count 判据，原始读数仍保存在帧日志。

helper 的原厂 stdout/stderr 保存至会话 `helper-console.log`，不直接输出到交互屏幕。
当前中文自动发现及操作说明见 `tools/lift_bench/README.md`；下文 M14 生命周期、
并发和故障边界仍适用，旧固定节点/BoardInfo启动描述仅适用于旧严格模式。

A 使用 `pmp4010::LinearSession`，B 使用 `drivers::p65max_s::Controller`。
Python 只通过 `lift_bench_c.h` 的 ABI 2 请求操作和读取快照，不包含运动协议。
配置 POD 为 1704 字节，快照保持 200 字节；ABI 1 明确拒绝，库 SONAME 为 2。

一块类型 41 USBCANFD-2 共用一个 helper、一个 SDK device owner 和一把进程级 SDK 锁。
默认 A 使用 `channel_a=1` 的经典 CAN 1 Mbit/s，B 使用 `channel_b=0` 的 ISO FD
1 Mbit/s / 5 Mbit/s、BRS。两个通道必须不同；台架不接受类型 43 的双轴配置。
厂商口号与 SDK 通道对应仍需首次回执确认，可在配置中互换。A 默认 ±50 mm、B 默认 ±30°。

## 构建与测试

```sh
cmake -S device/tools/lift_bench -B build-lift-bench -DCMAKE_BUILD_TYPE=Debug
cmake --build build-lift-bench -j4
ctest --test-dir build-lift-bench --output-on-failure
```

独立构建不依赖 ZeroMQ、protobuf 或生产服务。`KM3_BENCH_SANITIZER` 可选 `none`、
`address`（ASan+UBSan）、`thread`。ARM 使用仓库工具链；本台交付显式指定与 SDK
同包的 `libusb-1.0.so.0`，不替换板上系统库。
`lift_bench_concurrency` 保留同名 CTest；`KM3_BENCH_TEST_EVIDENCE` 指定离线原始证据目录。

## 共享生命周期与身份

父进程两轴各有 SCHED_OTHER worker 和独立 SOCK_SEQPACKET socket。子进程继承
fd198/fd199；即时绑定 re-exec 保留两个 fd。首次 Open 一次打开物理设备、分别初始化和
启动两个通道；类型 41 的经典模式使用 `LCAN_InitCANFD(fdEn=0)`，FD 使用 `fdEn=1`。
第二逻辑通道只附着；最后关闭停止两个通道并且只调用一次设备 Close，不自动重试失败。

配置仅一个 `serial`。metadata 候选恰好一个时可为空，界面显示“未登记序列号，按唯一设备绑定”；
多个候选必须登记并唯一匹配。真实身份由实际 SDK 打开的句柄及物理租约验证，绝不按 USB
列表顺序映射 devIndex、不伪造序列号。类型 41 的实际 BoardInfo 通道数须至少为 2。
所有版本/进程共用已有私有目录 `ownership_directory`（默认 `/data/km3/hwtools/lys-ownership`），
设备忙时拒绝 Open，包括 `--list-modules`。合作进程的租约不代替对非合作程序的现场检查。
Open/Close 可能 reset USB，列表不是无副作用操作。

## 并发和失败语义

helper 每轮最多处理每个就绪通道的一项请求并轮换优先顺序。每次 SDK Receive 的
`waitTime=0`；A 的 SDO 超时等待发生在父驱动层，不持有任何共享父传输锁，因此 B 仍能
发送保持流和执行停止。一个轴的驱动故障不会停止另一个健康轴。

**SDK 调用本身挂起会阻塞整个 helper，两轴都会失去通信。** 父 IPC 超时/断开锁存一个
共用原子错误；两轴快照均 `online=0,fresh=0,alarm=1,review_ready=0`，error 为
`ECommandTimeout` 或 `EDeviceOffline`。enabled/moving 保留最后观测值，不可据此认定停止。
这时需依现场规程使用硬件急停、承托及断电；杀 helper 不是电机停止或失能证据。
共享 helper 只 kill/reap 一次，收尸不持有父进程互斥锁。内部 IPC 每个通道保持唯一在途
请求，并校验通道槽、递增请求序号、操作、版本、绝对截止及 helper 完成时间。截止处仅零等待
读取一次已排队应答：只有本次匹配且完成时间未超过截止的应答可接受；晚完成、错序或无应答仍
锁存共享错误并隔离。父线程晚醒不把完成时间未超过截止的应答误丢，也不把晚完成升级为成功。
helper 分发前已过期的请求不进入 HAL/SDK；已进入的厂商调用无法取消，不重发。
IPC 启动 2 s、收发及 Timing 10 ms；最终
资源关闭单独等待 2 s，涵盖两通道关闭和 SDK/USB 释放，不重试。它们是 poll 预算，含调度
误差；不是 SDK、物理停机或整个清理路径的硬上界。不可中断的
内核等待仍可能延迟对应 worker 和最终 destroy；界面快照读取不等待收尸。

IPC helper 在 exec 前屏蔽 SIGINT/SIGTSTP，进入 `--helper` 后先忽略再解屏蔽，由父 TUI
处理 Ctrl-C 和拒绝 Ctrl-Z。独立列举模式不改变原信号行为；进程组、SIGTERM/SIGKILL 与
父进程死亡后的 EOF 清理不变。这不代表软件停止或安全退出已获物理确认。

双轴执行只保证两个请求同时获准入队，物理发送不可事务回滚。空格全停清除两轴队列和
审阅。报警确认不清驱动故障、不恢复未知传输、不自动重试。P65 停止产生反馈位置的 HOLD，
持续正 Kp/Kd 控制流；首次通信和退出前失能都要求人工承托负载。关闭要求 A 反馈年龄
≤300 ms、B ≤100 ms，时间戳非零且不在未来，两轴实测零速、无运动/排队/待停止；
B 必须经操作者双确认失能。首次关闭请求锁存待退出，之后拒绝新的运动、审阅、设零、
标定和 mock 改变，仅保留观察、停止、报警确认及双确认失能。未知反馈拒绝安全关闭。

P65 相邻零速度码不会被改写成0。独立 `Km3LiftMotionState` / Motion ABI1（96字节）
由 `km3_lift_bench_motion_state` 复制 worker 缓存：轨迹、原始非零运动反馈、近零速度、
位置稳定观测分开显示。只有健康普通匹配反馈可累计位置完全不变窗口，默认400ms；
其推导和边界见 P65 CONTRACT。稳定只表示软件观测，不表示刹车或负载已被支撑。
Config1704、Snapshot200、Diagnostics120字节均保持原ABI。
所有修改状态的 C ABI 调用必须由调用方串行，包括 Close、ReleaseUnknown 和 destroy。
后台释放任务执行期间仅允许 Snapshot/Diagnostics/MotionState 缓存查询并发；UI暂停停止、
失能、报警确认及关闭轮询等新的修改请求，释放完成且查询读者结束后才能 destroy。

显式双确认 FD 后，若新的健康失能观测与既有稳定窗口一致，可封存默认400ms供立即
Close；这仅放宽 B 非零一格速度和停止周期反馈造成的关闭卡死，不延长 `fresh`，也不把
特殊 Unknown 改成 ACK。窗口过期仍返回2004。此时可显式双确认调用
`km3_lift_bench_release_unknown(session, 2)`，仅在关闭已锁存、A已失能且无主机运动、
B已准入FD且无在途/采集/排队动作时进入 owner 收尾。2002表示仍在收尾，0仅表示通信
资源已join释放；随后 Motion 缓存中 `resources_closed=1/resource_release_unknown=1`，
Close仍返回2004。该操作不自动FD、不停止后再重发、不保证物理停机。UI确认文案必须
明确“仅释放通信，停止/命令结果未知”；资源释放完成后才 destroy 并恢复终端。

明确失能的 FD 一旦准入发送，后续停止或故障回调不能按旧 enabled 缓存重新启动 HOLD；
未知结果仍为 Unknown，原错误不被停止覆盖。尚未发送的首个 FD 被停止取消时，保留正常
Stop/HOLD 语义；重排后取消 FD/FC 不能洗掉既往未知结果。只有另一次明确使能的 FC 真正
准入才解除该屏障，并仍走原安全守卫。匹配确认且反馈新鲜的已失能轴，Stop 成功且不发帧。

## 日志与离线证明

A/B 各有 `frames.jsonl`（父 HAL）、`operations.jsonl`、`data.jsonl`，以及独立
`raw-sdk.jsonl`（子进程 SDK 原始 Attempt/Returned、ESI/过滤前 RX）。Attempt 不证明实际
SDK 进入，SDK 接受不证明总线发送完成。Trace 时间戳在 HAL 观察点生成，不代表文件写入
完成时刻。helper 唯一分发线程将原始记录复制至预分配 4096 条 SPSC 队列，生产者不做
格式化、文件 IO 或锁等待；独立 writer 负责两通道 raw 文件，SDK 后台线程回调不在此
单生产者约束内。磁盘写入/flush 不阻塞运行请求 ACK，也不会移到 ACK 后阻塞下次分发。
队列满或写失败保留显式 dropped/queue_overflows/io_failures 计数，经内部应答发布到父
每通道原子缓存，
`ReadIsolatedTraceHealth` 只读缓存，不进行 IPC/SDK/文件 IO；运行请求不会为诊断计数写盘。
最终 Close 或首次 Fail 的 `transport-events.jsonl/raw_trace_status` 保留最后缓存计数
（scope=last_known_advisory、completeness=unconfirmed），known_loss=false
不是完整性证明；异常关闭/kill 的 final=false，只有正常 Close 成功才标 final=true。
失败时先锁存、shutdown、捕获退出状态、SIGKILL 并发布可收尸 PID，再尽力写诊断，
慢盘不会把 kill 推迟到日志之后；其他非实时 IO 和最终父 destroy 仍无硬耗时保证。
这些日志故障不伪造 TX 未调用、不重发命令。正常最终 Close 在原 2 s 预算内 drain writer，
每个 raw 文件写 `trace_summary` 的 complete 与计数后才应答；缺 summary 或 complete=false
均不能声称日志完整。若文件本身不可写，以父诊断计数为准；父诊断也为尽力写入。
writer 若永久卡在 IO，最终 Close 仍由原父超时执行一次 kill/reap。日志均在非实时路径，
快照互斥不覆盖文件 IO。

`transport-events.jsonl` 尽力记录首个 IPC 失效原因、清理前观察到的 helper 退出状态及最终
waitpid 结果；清理 SIGKILL 与原始退出分别标记。日志不可写不改变已锁存的原始错误。
Linux 宿主 CTest 的 `lift_bench_helper_ipc` 覆盖及时排队/晚完成/错序应答、过期未分发、
有界队列溢出、写失败计数及正常 summary；`lift_bench_helper_signals` 通过真实前台 PTY
与注入 SDK 验证信号、
启动窗口、父死和进程组回收；不执行真实 SDK/CAN。交叉构建不运行该测试。

## 机械设零与审阅一致性

新增 B 专用双确认 action15 `KM3_LIFT_MECHANICAL_ZERO_WITH_CAPTURE`。操作者明确确认
负载已承托，以及“必要时 FD 打开线圈后 EF 修改当前位置坐标”的组合范围。新鲜安全
失能状态可直接 EF；否则单次 FD 后，仅新鲜安全失能观测可准入一次 EF。流程不自动
使能、不发送 FC/HOLD/轨迹，不确认报警、不重试未知写。已知硬件故障、扭矩或设零
速度前提不满足时不能准入 EF；反馈超速保护关闭也不放宽 `abs(v)<=0.01rad/s`。
EF 必须严格匹配当前 MSGID、无故障/安全失能、扭矩合法，且反馈位置在一个最大位置
编码格（12.5/32767rad）内，才表示本次当前零点读回 Confirmed。特殊旧 MID 例外仅适用
FC/FD；FD 可能仍为 Unknown，不能被 EF 的 Confirmed 洗成因果确认。

独立只读 `km3_lift_bench_zero_operation` 返回 `Km3LiftZeroOperation` ABI1（112字节），
原四个 POD 布局不变。`operation_seq` 在 action15 接受入队时增长；排队取消也发布
Finished/Unknown，不能等到无限 pending。使用请求前基线，只认更大序号的终态；
`active=0,stage=6,phase=2,zero_readback_confirmed=1` 才表示当前 EF 零点读回确认。
阶段为0 Idle、1 Requested、2 QueuedDisable、3 AwaitDisabled、4 QueuedZero、
5 AwaitZero、6 Finished；phase 沿用 Accepted0/Sent1/Confirmed2/Failed3/Unknown4。
FD/EF 各自保存 admitted/phase/msgid/mono_us，不以一个 bool 合并结果；后续普通反馈、
另一次使能或 Stop 不覆盖上次操作证据。查询只复制缓存，非法 size/version 不改输出。
action-result15 的0仍只表示入队；不能由此显示“设零成功”。原 action10 的 A method35
和 B direct EF 行为保留，未对旧调用者隐式添加 FD。

取消标志保持到 EF 终止；Stop/q/Close 禁止未准入后续帧，已准入 FD/EF 不可撤回，
取消或传输错误保留 Unknown。FD 准入屏障不因 EF 解除；需要另一独立明确使能请求
才能准入 FC。EF 准入撤销坐标变化前的稳定窗口/退出封存，不借机械零操作建立静止
证据。历史主机陈旧锁存不会取消已明确请求的组合采集，但其新故障和通信失败仍终止，
UI 报警保持需人工确认。`persistence_verified` 固定0：CAN EF 掉电保持须后续实机复验。
B 操作/数据日志记录 `zero_operation_seq/active/stage/phase/error` 与独立 FD/EF 结果、
`zero_readback_confirmed/zero_persistence_verified`；完整字段见 C 头文件。

action10在A执行E06方式35当前位置机械设零，在B提交EF；均需独立双确认。A逐阶段
检查取消、静止、607C与控制选择/标定，核对方法35后才短暂使能；要求新的完成状态与
6064=0，最后恢复失能PP。失败不自动重新设零、不写1010或位置恢复参数、不发NMT，
SDO不确定后仍禁止清理重发。成功只证明当前零点读回，掉电保留须实机断电复验。

新增同步无帧 `km3_lift_bench_invalidate_review` 撤销指定轴或原子双轴审阅，generation
阻止旧后台审阅重新发布权限；尚未启动的旧审阅/执行队列可撤销，已经准入的发送不可
撤回。原ABI2配置1704字节、快照200字节未变。独立只读action-result查询保存每类动作
最近一次完成序号和结果，不被其他操作覆盖；B机械设零的返回仍只是异步准入。

测试额外保留 `cadence.jsonl`、`stop-evidence.jsonl`、`shared-sdk-timing.jsonl`。
最后一项通过内部 C++ IPC 从真实 helper 进程的 `GetLysSdkTiming()` 取两次快照；同一
双通道窗口内给出调用数和八桶持锁时间分布增量，`max_hold_us_cumulative` 明确是进程累计
最大值。桶为 ≤1/10/50/100/500/1000/2000/>2000 µs。挂起未返回的 SDK 调用不计入完成
时间统计。所有这些数字均为注入假 SDK 的离线观测，不是实机周期或物理保持保证。

M13 两卡测试替换关系（其它原场景保留）：

| 原场景 | M14 替代 |
| --- | --- |
| `A_SDK_hang_B_30_send`，两个 helper，A 挂起仍声称 B 可发帧 | `shared_SDK_hang_both_Unknown`：同一 helper 真实 SDK 回调挂起，两通道均失效，B 不得确认停机 |
| `A_entered_fakeSDK_hang_B_P65_stop` 及其 barrier，独立 SDK 锁下 B HOLD ACK | 上述共享挂起场景检查 B 无新增 SDK 接受 TX，两个 Session 快照同时 Unknown/alarm；不保留虚假的 HOLD 成功结论 |
| `B_P65_moving_before_SDK_hang_then_HOLD_after` cadence | `single_card_dual_channels`：同一 helper 内 A 经典 SDO 轮询与 B FD 运动的 cadence 和子进程 SDK 锁统计 |
| 两张卡分别 `FAKE-A`/`FAKE-B` 的串号配置 | ABI 2 单 `serial`、类型 41、不同的两个合法通道；非法类型/同通道在启动任何 helper 前拒绝 |

原 `A_entered_SDO_wait_B_independent_stop` 继续保留；另在 `shared-sdo-overlap/` 重跑同一
生产 Session/Run、同一 helper 的两个真实逻辑通道，确认 A 150 ms SDO 等待尚未结束时
B 已实际发送完整 HOLD 并收到匹配 ACK。测试仍通过 8 个原 C ABI 导入调用真实 DSO；
重命名的源级 Session fixture 不替换任何 DSO 导出。


A 速度设置现提供明确的原生 mm/s 能力：`KM3_LIFT_LINEAR_SPEED_ABI=1` 与
`km3_lift_bench_linear_speed_abi_version()`。`km3_lift_bench_request_linear_mm_s`
仅接受 A 的绝对/相对审阅（action6/7），目标 mm、速度 mm/s，直接进入原生
`LinearSession::Review`，按当前校准换成线上的速度单位。新客户端缺少该能力必须拒绝
A 审阅，不回退旧 rpm 入口。新的物理默认值 1mm/s 等于旧 4mm/转下的15rpm。

既有 `km3_lift_bench_request` 的 A 速度仍为 motor rpm，B 仍为 deg/s；ABI2 和所有
独立 POD 布局保持不变。`review_speed` 在 A 始终为 mm/s；`review_input_speed` 保留
对应入口输入，新入口为 mm/s、旧入口为 rpm。操作日志用 `request_speed_unit` 标识
本条审阅输入，非审阅为 `not_applicable`；`review_input_speed_unit` 独立保留上次审阅
输入单位，初始为 `unknown`；`review_speed_unit` 是 A 的 mm/s 或 B 的 deg/s。
审阅之后的执行、Stop、ACK 不会把既有审阅输入误标为 rpm。校准、零点、范围和既有
审阅失效规则、live 速度/加减速/位置上限与超时保护保持有效。

## 显式手动清错与原始错误缓存

`RESET=5` 是用户主动请求。A 双采样静止并核对607C后执行原有6040的0→80→0，读回新鲜失能、Fault已清且1001活动错误寄存器为0，保持失能，不自动使能。603F是最后错误，允许历史码保留；普通warning且1001=0只保留显示，不制造故障或通信隔离。1001/1003/603F均不写。A Poll新增1001只读采样，活动错误立即撤销运动权限；活动错误上升时至多一次既有快停，不等到轨迹超时。

B 的厂家协议无独立清错帧；手动`RESET=5`明确表示“恢复并重新使能”，要求`confirmations==2`（对象预览加一次独立确认）。仅此入口允许从陈旧或已有故障缓存发送一次FC，不借旧位置进入HOLD，不暗发FD/EF。新接收的安全、无故障且已使能状态才锚定当前位置，普通HOLD仍须严格MSGID匹配。StateObservation策略仍可保留FC的命令结果Unknown，而独立记录已观察到故障解除；action_result5直到首个普通HOLD匹配或失败/取消才结束。持续故障、过温、无回包、迟到、取消或Send失败均不重试、不自动续行。普通Enable继续拒绝故障。

新增`KM3_LIFT_FAULT_STATUS_ABI=1`的64字节`Km3LiftFaultStatus`，由`km3_lift_bench_fault_status_abi_version`报告能力，单机`km3_lift_bench_fault_status`及多机`km3_lift_multi_fault_status`仅读缓存、不发帧。包含读值有效/新鲜度、独立设备Fault/warning/活动报警、运动禁止/通信隔离、A的6041/1001/最后603F及B的原始faultbits/采样时间。旧ABI2/Multi1布局保持不变，终态继续使用action_result5序号与结果。设备恢复成功且新鲜、无活动错误/隔离时，显式清错也确认本台主机提示；后台和`!`均不伪装设备清错，不清历史Unknown或通信隔离。原始设备字段同步写入数据/操作日志。

## M31 通信资源交接扩展

`transport_handoff_c.h` 的独立 ABI1 不改变已有 POD 或旧 create 的行为。
新 discovery create 成功扫描后保留真实打开的双通道与唯一 helper；
`handoff_ready` 与 `resources_closed` 分开，保留时后者始终为0。
`restart` 复用同一物理 owner；单台/多台 from-discovery factory 校验身份和候选，
只消费一次，将通道所有权转移后不再 Open SDK。销毁 scanner 不关闭已转移资源。
取消仍由后台关闭真实资源，完成后才发布 resources_closed；退出不等待未来的 USB 枚举。

成功交接后 raw SDK trace 继续写原 discovery 目录，session.json 的
`raw_sdk_trace` 明确记录 A/B 路径；工作集的 frames.jsonl 则记录工作集发收帧。
SDK 的正常最终关闭记录不代表此前通信失败。Python 对同进程取消/失败后的重开
要求观察指定唯一物理口的新 busnum/devnum，稳定1秒；12秒未满足则拒绝 SDK Open，
保留原 generation，允许操作员检查连接后重新发现。首次发现与正常交接不经过此等待。
若关闭前 generation 未知，必须在等待期间实际观察缺失后再出现；现存旧节点不能通行。

离线针对性回归：`test_lift_discovery <helper> handoff-only`，包含四B ID映射、
实际 fake SDK Open/Close 次数、R复用、单/多台转移、配置拒绝及取消关闭。
