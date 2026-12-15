# P65MAX-S 契约

手册与反馈能力唯一来源：[型号 README](../../../docs/硬件手册/P65MAX-S/README.md)。
适用 bus=`usb-can-1`，kind=`lift`，角度单位度；线帧仅专有 CAN FD，禁止伪造 CANopen OD。

| 函数 | RT 可达 | IO / 分配 / 线程归属 |
| --- | --- | --- |
| Encode / EncodeSpecial / Decode | 否，本轮不接实时线程 | 纯定长计算，无 IO，无分配 |
| 构造 / Configuration | 否 | 配置快照校验，读取 HAL 能力；借用 HAL |
| ReviewTargetDeg / Snapshot / CarryAuthorization | 否 | 纯计算，不发帧；与 owner 串行调用 |
| Enable / Disable / SetTargetDeg / SetSpeedDegS / Stop / SetSoftwareZero / MechanicalZero | 否 | 更新固定状态、门控，无 IO；同一轴 worker |
| Tick | 否 | Receive(0)有界轮询、最多一次Send；同一轴 worker，底层厂商调用可能阻塞 |
| 析构 | 否 | 不发帧、不失能、不隐式机械动作 |

外部 runtime 为每轴分配独立 worker，跨界只传请求与快照；Controller 自身不是并发安全对象。
`State.trajectory_active` 表示主机 Move；`feedback_motion` 保留原始解码速度是否非零，
速度值从不因显示或退出判定归零。`stationary_observed` 仅是新鲜的“位置稳定观测”：
非 Move、健康且速度码在 `0x7FFF..0x8001`，仅成功匹配的普通 Control 反馈可以累计；
位置码必须完全不变、至少三个不同时刻样本，间隔不超过反馈最大年龄。窗口按两个最大
位置量化格除以最小非零速度量化格，向上取整主机周期后再加一个采样相位周期，默认
400 ms。位置变化、故障、接收错误、样本间隔过长或新轨迹撤销观测；MID0和特殊旧帧
不能建立窗口。`moving = trajectory_active || (feedback_motion && !stationary_observed)`；
单个精确零码仍保留原有 `moving=false`。过期后 `stationary_observed=false`，非零速度
重新显示运动反馈；旧值不表示当前状态。这些软件观测不能排除量化分辨率以下的运动，
不证明物理停机或刹车。
校验错误零发帧。Send 失败不重试，结果 Unknown；接收错误/过期禁止轨迹自动恢复。
只有已发送匹配非零 MSGID 能 Confirm；MSGID0 仅状态观测。
普通运行帧与 EF 的不匹配非零帧不刷新有效数据。
MSGID 1..65535 循环，发送前必须观测 RX 队列为空；单条在途，deadline 后 Unknown。
普通 Control 和特殊命令的匹配接收窗口都严格为 `sent_us < received_us < deadline_us`；
同一发送时刻、期限相等或更晚才轮询到的同 MID 不能确认。普通 Control 在 RX 轮询前
按原固定期限退休为 Unknown，不刷新反馈、成功匹配计数或稳定窗口，不用迟到位置重锚。
后续普通 MID0 仍可更新状态与新鲜度，不能确认原命令或恢复已超期的 Move。
排空只能消除已到队列的历史应答，厂家未规定迟到寿命，不能数学上排除未来迟到帧回绕碰撞。

2026-11-12 用户协议证据例外：`Config.special_reply_policy` 默认
`SpecialReplyPolicy::StateObservation`，适用于本型号所有设备、空载、带载与生产调用；
不依赖进程环境、物理端口或本台身份。`Strict` 保留用于诊断及原严格行为回归。
这不启用生产注册、不自动使能或重试，也不放宽普通运动、故障、扭矩和取消守卫。
反馈速度保护遵循下述用户后续决定。
原因是已观测固件在 FC/FD 应答中返回 MID0 或上次普通运行帧的旧非零 MID，
而普通运行应答仍匹配当前 MID；厂商原文仍规定回显，不能把实测差异写成厂商保证。

只有 FC/FD/CaptureDisable 已实际排空 RX、HAL Send 成功、仍在当前单条在途窗口内，
且接收时间严格晚于发送、严格早于固定30ms默认期限的同 joint 完整合法状态，
才允许旧非零或 MID0 形成特殊状态观测。状态来源记为 `SpecialReply`，累加
`special_observation_count`，保留最后 `special_observation_source/msgid/mono_us`。
安全且期望使能位符合的新观测可退休在途特殊命令；其因果结果仍为 `Unknown`，
由 `special_command/special_phase` 独立持久记录，后续普通帧的 `Confirmed` 不覆盖它。
`capture_disable_phase` 另行保留采集 FD 结果。`observation_source` 表示最近一般状态来源，
可被后续普通匹配反馈覆盖；`matched_reply_count/mono_us` 只计成功的普通 Control 匹配。
`disable_admitted` 是主机准入屏障，不是物理失能或安全停机证明。

显式 FD 的健康失能观测若与已建立的稳定窗口位置一致且速度仍在一格内，可封存最多
一个稳定窗口时长的退出观测，默认400 ms；新故障、矛盾观测、接收错误或新发送撤销。
封存仅用于资源关闭，不延长一般反馈的新鲜度，不确认 FD 因果结果。新鲜健康失能且
无既往错误/安全锁存时 Stop 可无帧成功，原特殊 Unknown 保留。台架独立 Motion ABI 1
提供上述缓存，原 Config/Snapshot/Diagnostics ABI 布局不变。正常 Close 仍不自动 FD，
P65 enabled HOLD 不退出。封存过期后的显式双确认 `release_unknown` 仅在 A 已失能且无
主机运动、B 已准入 FD 且无在途/采集/排队动作时释放通信资源；owner 在最终边界停止
Tick/Poll，join后返回0，仅表示资源释放完成。独立状态记录 `resource_release_unknown`，
之后 Close 保持返回未知，绝不冒充正常 Close 成功或物理安全确认。

上述时间仅证明本次软件接收窗口，不能证明反馈在本次特殊帧之后物理生成；
排空与发送之间进入或之后迟到的旧状态仍可能被接纳。用户明确接受此残余风险。
窗口退休后，后续旧非零 MID 在普通 HOLD/Move 窗口仍被拒绝且不刷新反馈/新鲜度；
普通 MID0 继续仅作状态观测。EF 不使用此例外、不改变坐标和机械零位的严格门控。
危险观测（故障、期望使能位不符、扭矩超限，或显式启用反馈速度保护时的速度超限）
立即失败并锁存，
包括直接 FD；同批后续健康数据不能洗掉失败或触发 FC/HOLD。

显式 EnableWithCapture 仍先单次 FD，再从新安全失能观测准入单次 FC。
FD 与 FC 各有原始固定应答期限，不因轮询或接收洪泛延长；每 Tick 最多32次接收、
一次发送，未实测排空不能准入新帧。FC 的新安全使能观测直接锚定当前位置 HOLD，
不走等待超时后 Stop 重发的绕路；取消标志保持到首次 HOLD 的最终准入检查。
FC 已准入不能撤回，取消会禁止从缓存使能状态恢复 HOLD；Send 失败立即终止且不重试，
后来旧 MID 或 MID0 状态不能消除 Unknown、传输错误或屏障。

显式 `MechanicalZeroWithCapture(now, reviewed, confirmed, cancel)` 是独立的双确认
操作：确认范围包含“必要时单次 FD 打开线圈、随后 EF 将当前位置改为机械零”。它复用
上述 capture 的接收排空、单条在途、每阶段固定应答期限、最终原子取消检查和单 owner；
不调用 Enable、不发送 FC、HOLD 或轨迹。已有新鲜、安全失能观测时直接排队 EF；否则
仅同一配置 joint 发一次 FD，并要求发送后软件接收的新失能状态。FD 仍可按特殊状态
策略保留 Unknown，不能将该观测称为因果 ACK。已知硬件故障直接拒绝，不自动复位。
新失能观测必须无硬件故障、实测扭矩在原限值内、`abs(velocity)<=0.01 rad/s`；
反馈速度保护默认关闭也不放宽这个设零前提。旧的主机陈旧锁存不取消正在执行的显式
操作；本操作的新硬件故障、传输错误、状态矛盾和期限仍立即终止。不自动确认 UI 报警。

EF 不使用 FC/FD 的 MID 兼容例外。仅当前 EF 的非零 MSGID 严格匹配、接收时间严格
晚于发送且早于其固定期限、反馈仍满足上述失能/速度/扭矩/故障条件，并且
`abs(position)<=12.5/32767 rad`（一最大位置编码格），才记录零点读回 Confirmed，
将会话 `zero_rad_` 改为0并保持 Idle/失能。仅匹配但非零或不安全的读回为 Failed；
超时、发送失败、接收错误或取消为 Unknown，不重试 FD/EF。EF 准入即撤销旧稳定窗口
和退出封存，成功也不建立物理静止或新的软件稳定窗口。原 `MechanicalZero` 仍仅直接
排队 EF，拒绝 enabled/陈旧状态；其成功读回使用相同严格条件，不隐式添加 FD。

`State.zero_operation` 独立保留上次显式组合操作的阶段、结果、FD/EF 准入时间/MID/phase
及零点读回，后来的普通匹配、Stop 或另一次 Enable 不覆盖终态。取消标志借用期延续到
EF 终止；FD 已准入后保留 `disable_admitted`，EF 不解除屏障。Stop/Close 只取消未准入
帧；已准入 USB 调用不能撤回。外部 runtime 在入队时产生操作序号，排队后被取消也
发布 Unknown 终态，无无限 pending。台架独立 ZeroOperation ABI1 为112字节；原
Config1704/Snapshot200/Diagnostics120/Motion96字节不变。手册描述机械零点单圈记忆，
但本项目没有 CAN EF 掉电重启复验；`persistence_verified` 固定为0，禁止宣称已持久保存。

停止先取消未发出的动作，锚定当前位置并持续带 Kp/Kd 的 HOLD；当前物理事务不能抢占。
反馈过期、故障或 HOLD 预测扭矩超限时不发送新运动，也不隐式失能，物理停止结果未知。
M29 原生位置准入：Review、Execute、Prepare 与最终共同准入均按最终线位置及实际
反馈校验预测扭矩；Kp/Kd/Tff按实际编码值计算，Vcmd固定0。超限拒绝该目标，不发
部分位置，不二分缩步、不修改用户增益或扭矩门限。首个运动Control已是最终Pcmd，
后续周期相同。协议没有位置profile/限速字段，SetSpeedDegS明确返回拒绝。
旧max_speed/max_step配置仅兼容校验与可选实测保护，不是原生位置轨迹推进参数。
Move并非一发目标即结束：须目标发出后新的严格匹配反馈在量化最终目标容差内、
速度在零点正负一个编码格内，才转Hold并建立既有位置稳定窗。原始速度不清零。
`native_arrival_timeout_us`为有限观察上界（默认30000000us，合法1000000..600000000us），
在SetTarget开始，不按距离/速度推算、不延长；超时不恢复旧goal，不冒充到位。
旧TrajectoryLimit布局保留，正常缩步标志/历史计数不再增加；独立NativePositionState
ABI1为104字节，包含owner发布的真实配置、目标、预测、拒绝原因、发出/到位与期限。
无IO的ValidatePrepared先校验全部候选，再在同一owner和timestamp提交全部准入，
不得部分准入后因后轴校验失败留下不能取消的token。
实测扭矩异常和显式反馈速度保护仍锁存报警并沿既有安全HOLD规则处理。
普通 Move 应答超时后停止新帧并锁存报警，不重新锚定、不自动恢复原轨迹。
若超时前已存在合法 HOLD（包括人工 Stop 已建立的目标），保留该目标，不从迟到反馈
重锚；后续 tick 仍须通过新鲜度、故障和扭矩守卫，才以新 MID 继续正常位置保持。
这不会重试原 Unknown 命令；原帧不因迟到应答变成 Confirmed。反馈失效则停止流并报警。
主机断电、崩溃或供应商 SDK 卡死会中断 HOLD。watchdog 的动作未被手册定义，
必须现场确认硬件支撑和故障对策，禁止把失能当机械刹车。

2026-11-12 用户后续决定“取消超速保护，不用保护”：
`Config.feedback_speed_guard_enabled` 通用默认 `false`，不设设备、空载、带载或生产白名单。
反馈速度单独超过 `max_speed_rad_s` 不再拒绝 Enable、capture、Review 或特殊帧，
不再冻结 HOLD/Move，也不再排除健康的普通匹配反馈计数；配置值在 Configuration 和
`State.feedback_speed_guard_enabled` 中可见。`true` 仅供诊断及原有保护行为回归。
此开关不改变 `max_speed_rad_s` 对命令设速的范围校验、轨迹预算和最大单步限制，
不改变软件零位和 EF 的原始 `abs(velocity)<=0.01 rad/s` 静止前提。
速度仍参与原阻抗扭矩预测；Move按上述预算限制进展，当前位置不安全或HOLD预测
超限仍拒绝，不属于反馈超速保护。
MSGID、期限、新鲜度、故障、扭矩、限位、单 owner 和取消语义均保持原约束。


多关节聚合接口：`PrepareTick` 只生成本地候选，`AdmitPrepared` 与 `CompletePrepared`
只作用于实际参与同一物理 Send 的候选；一次共同取消检查后不可逐成员再读取消标志。
非候选 powered 槽必须由该 Controller 的只读 `CarryAuthorization(now_us)` 授权，
`MultiP65Slots::Build` 核对缓存与许可字节一致，最终共同准入时 `ValidateCarry` 重取当前
许可再核对所有携带槽。缺少许可整帧返回 Busy，不补中性槽、不制造安全锁存或假 Sent。
未发目标的Move、Suspended、超期在途、故障、扭矩异常、捕获或排队特殊动作不许可携带。
已经发出的原生最终目标可按原字节携带，仍检查新鲜度、严格在途期限及最终线值预测扭矩。
已使能轴仅能携带仍新鲜、健康、允许 HOLD 的当前正常槽；携带回复不确认其旧命令，
不更新该轴 matched/stability/phase。显式全部 powered 各有 FD 候选可从未知初态发出。

已失能槽有独立、仅限本 owner 的中性携带许可：本 Controller 的 FD 已真实准入，
且在本次严格窗口新收到健康失能观测后建立；或 EF 已准入后，由当前严格匹配、
安全失能且一格内零位的 Confirmed 读回建立（直接 EF 与组合 m15 相同）。
EF 准入仍先撤销旧许可和旧坐标普通槽；成功只恢复新坐标的中性槽许可，不能重发旧 HOLD。
不匹配、MID0、错误/超期/同发送时刻或不安全 EF 读回均不得建立。
因此 m15 成功后的失能成员不会阻塞其它已使能成员的合法 HOLD；反馈仍自然过期。
初始 MID0/FD 前缓存不能建立此许可；
FC/FD 兼容状态观测仍按原策略保留因果 Unknown。该许可可跨越反馈最大年龄，保证
全部 FD 采集后人工隔数百毫秒逐台操作时，其余已失能槽仍可承载零增益中性值。
它不延长 `fresh`、不增加 matched/稳定窗口、不确认 FD，不表示制动或物理安全。
新 FD/FC/EF 准入、任一合法 enabled/故障/超限反馈、收发异常立即撤销；排队/在途/采集
期间不许可携带。聚合 HAL 失败后 slots 进入 uncertain 禁止后续帧；重建 owner 后许可
从空开始，不跨重连保存。仅已明确失能槽可用此例外；任何已使能携带仍要求当前新鲜 HOLD。

`max_step_rad` 必须至少为项目实际有符号位置编码的最大格 `12.5/32767 rad`
（负半轴为 `12.5/32768 rad`）；小于该值配置拒绝，不静默增大用户单步上限。
默认 `0.001 rad` 不变，仅保留旧配置兼容校验；原生位置不消费或累积此预算。

主框架显式生产名单已提供注册入口，runtime_enabled=true、software_only=false；生产 Create 仍返回 ECommandRejected，真实 Create/owner 接入待 M36 P3e，生产 HAL 工厂待后续接线。

M34 手动增益配置：`PositiveControlGains` 使用实际协议 Encode 检查 Kp/Kd 两个
uint16 字段均非零；初始配置和运行中 `SetTuning` 共用此判据。小于编码分辨率的
正浮点值不视为有效正增益，不静默钳位。运行中更新仅限健康静止 HOLD，或具有本
owner 既有健康失能中性许可的 Idle。后者允许反馈自然过期后的纯主机参数编辑，
不增加帧、不刷新观测、不改变中性槽，也不宣称机械已静止；后续显式使能及运动
仍须重新满足新鲜度和全部准入条件。
不发帧、不改目标、不复位或使能，原已准入正常保持帧保持原字节，后续控制使用
新值；同时检查实测扭矩、新配置的保持预测扭矩及既有在途/捕获/准备状态。
Kp/Kd 的上界仍来自协议 500/5，主机扭矩约束不等于硬件实时限幅。

2026-11-16 手动台架调试例外：`tools/lift_bench/run.sh --debug` 自动进入多机界面，
通过独立 B debug policy ABI1 在创建会话时冻结策略。仅该显式入口将 B 的
`software_position_limits_enabled`、`host_torque_limit_enabled` 设为 false；旧工厂和
生产默认均为 true，A 不受影响。关闭软件角度范围检查仍保留软件零点/方向转换后的
协议位置编码范围与有限数校验。关闭主机扭矩预算同时作用于目标预测、反馈、调参、
保持、到位、静止/失能观察和共同帧携带中的扭矩子条件；各流程的其他状态、故障、
新鲜度、速度、因果、在途、取消和关闭条件继续执行。原扭矩配置保留且须合法，
但本调试会话不据此限幅或拒绝。策略不写入持久设置，退出后不继承。

调试 `k` 仅输入 Kp、Kd，组选逐台保留各自扭矩配置，仍按原生终态确认或报告未知，
不自动重发。新值用于后续控制帧，已准入帧保持原字节。界面逐台显示请求角度、反馈
与反馈减请求的误差；仅本次执行已发目标且当前反馈严格匹配时给出数值，不把旧票据、
MSGID0、过期或失败观测当作本次有效精度。量化目标可在诊断查看；这些是编码器反馈
误差，不代表独立量具测得的机械精度。本入口不自动遍历参数或新增精度记录。

同组停止时，已取得本 owner FD 失能中性许可、无故障/不确定/特殊在途且处于
Idle 的成员，反馈自然过期后不会仅因一次无帧 Stop 而撤销该既有许可。
此 Stop 仍返回拒绝/未知，不延长 fresh、不确认失能；没有原许可的成员不能取得
许可，已使能、故障、收发异常、待处理 FC 等状态继续拒绝携带。

### M36 P3e owner checkpoint (local evidence only)

Production registration borrows generic fixed-mailbox `BindingAdapter`. One
SCHED_OTHER physical ch0 owner runs on an independent absolute 10ms schedule,
using actual MultiJointBus/MultiP65Slots and Controllers. It stages each original
on_position authorization outside native Enable. Every powered disabled member
without genuine carry needs its own unexpired policy/epoch/freshness permission
before any FC. Prepare/Build/final common validation/all Admit precede exactly
one physical parent IPC Send; all Complete calls receive that identical result.
Cancellation after native queue/preparation permanently tombstones affected
same-generation Controllers and conservatively fences B: canceled FC cannot be
revived. B protocol faults do not poison A; genuine shared IPC failure does.

FC feedback establishes a same-generation anchor, then real common all-HOLD
precedes the single native final target. Original leases are never renewed;
ordinary target carry and independently approved Stop HOLD have separate
provenance. No startup/reconnect/Stop/Close/destructor path invokes Disable,
MechanicalZero, capture or recovery. FD/EF reachability is zero. Unknown initial
enabled state is not taken over, and no feedback remains Missing. Instance age
is independently min(instance,100ms), without relaxing native30ms reply or400ms
stability windows. Samples expose actual degrees/enabled/temperature/voltage
and raw Byte9; torque is not current and angular velocity is not m/s. Stop has
no mechanical predicate and remains Unknown/Unconfirmed. Local native/facade
fake RX tests and an explicitly decorated old Host are not complete production
Host/helper/pipeline or hardware acceptance; P3f/P3g remain pending.

### 显式台架调试的主机步进模式

普通配置、生产默认、旧工厂与每次新会话仍为 `NativePosition`。只有上述两个调试
策略均显式关闭的 Controller 才允许 owner 通过 `SetMotionMode` 选择 `HostStep`；
不改持久配置。两种方式均保持 Vcmd=0 与当前有效 Kp/Kd，不重新使能、设零或 Anchor。
切换只改未来新目标的推进方式，保持原先已准入 HOLD 参考值，不产生帧。

HostStep 恢复最早版本的固定周期预算：从**上次已准入参考**向量化最终目标推进，
每周期增加 `min(max_step, speed*period)` 余量，余量最多为 max_step；量化结果若
超过余量则退一格，只扣除实际推进距离。延迟不补步；不每周期从反馈重起。
Prepare 的 setpoint、余量和控制阶段均在未 Admit 的 Cancel 时回滚；Admit 后 HAL
失败是 Unknown，不回滚成未发，也不重发。共同帧 Carry 仅重复该轴上次已准入参考，
不会消耗余量或推进参考。调试关闭的扭矩预算不在步进中恢复。
`State.final_reference_tx_us`在本次最终参考第一次不可撤回准入时记录；后续重复
最终HOLD不刷新，HAL失败仍保留该时间与Unknown，不冒充成功。新目标、Stop、
Anchor、软件零点或特殊命令撤销旧时间。台架独立BMotionMode ABI1为104字节，
通过同一owner缓存发布该时间；原NativePositionState104与Diagnostics120不变。
调试精度只接受晚于本次最终参考时间的普通严格匹配反馈，中间小步ACK不能给数值；
这不要求先达到最终容差，也不将参考发送或反馈误差称为机械到位证明。

步进速度和最大每帧步幅为独立会话参数，默认 0.1 rad/s 与 0.001 rad，
速度仍不得超过现有 `Config.max_speed_rad_s`（默认0.1 rad/s，约5.72958度/s）；
零、负、非有限数以及转换为 rad/s 后下溢为零均拒绝。步幅至少为12.5/32767 rad，
最多12.5 rad；不静默抬高小步幅。旧 Review.speed 兼容槽不解释为这两个参数。

参考耗时与有限观察预算按量化最坏推进估计。设正/负最大和最小格为
`q_max=12.5/32767`、`q_min=12.5/32768` rad，周期为P，回复期限为R，
`d=min(max_step, speed*P)`，D为最终量化目标与已准入参考的距离：

- 若 `floor(d/q_max)>=1`，周期数上界为 `ceil(D/(floor(d/q_max)*q_min))+2`。
- 否则，周期数上界为 `ceil(D/q_min)*ceil(q_max/d)+2`，保留亚量化格余量。
- Review.estimated_seconds 是此周期数乘P的**参考推进时间**，不是物理到位ETA。
  固定每帧0.001rad的预算只能推进两个协议格，不能直接按距离/设速估算。
- 总观察预算为周期数乘 `max(P,R)`，再加原来的 native_arrival_timeout_us 反馈余量。
  总预算超过3600秒或计算非有限即拒绝目标（rejection_reason=4）；不入运动。
  Driver与multi owner使用同一ArrivalBudgetUs，合法慢ACK也有预算；无限Carry、
  接收背压或调度延迟不保证完成，到绝对期限仍保持原超时/Unknown与不自动重试语义。

参考到终点后仍须发送最终目标，并收到本次严格匹配的新鲜健康最终反馈；多机完成
还须满足目标容差及既有稳定窗。新增 reference_sent/reference_complete 只表示主机
参考事实；旧 native_target_sent 仍只在**最终目标**准入后成立，native_arrival_observed
不使用中间参考的匹配作为最终到位。误差仍以最终请求为基准，未新增精度采样或报表。
