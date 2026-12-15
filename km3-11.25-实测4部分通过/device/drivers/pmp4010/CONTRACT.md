# pmp4010 驱动契约

接口以 `driver/pmp4010_driver.hpp`、`driver/pmp4010_linear.hpp` 为准。反馈能力只在 [硬件索引](../../../docs/硬件手册/PMP4010/README.md#反馈能力唯一声明) 声明。协议组帧、SDO/NMT、CiA402 状态判据由 `km3_canopen` 提供；本驱动只做型号访问和运动编排。

## M13 的明确例外

用户 2026-11-11 决定移除 PMMP4010B C++ 的 `#error` 毒化及全局 `kOdVerified` 发帧阻断。`od.json` 未改，97 entries 保持 **90 verified、5 unverified、2 assumed**；全部字段、status 和 cite 保持原始字节。生成头中的 `kOdVerified=false` 由真实计数产生，不接受宏伪装为 verified。未核对或非寻址结构项依旧不能用于读写。模板与框架默认行为本轮不改，未来是否调整仅为候选。

五条 unverified 为 `node_guard`、`emcy_cob_id`、`sync_period`、`sdo_timeout`、`stop_option_605BC_missing`；两条 assumed 为 `brake_failsafe_behaviour`、`vendor_factory_value_policy`。名称和完整来源始终以 `driver/od.json` 为准。verified 表示手册有依据，不表示本机参数、抱闸或带载已验证。

## 线程与生命周期

所有方法均非 RT；同一实例不得并发调用；同一物理总线的 SDO 接收队列由运行时单 owner 串行管理，可顺序调用多个节点实例。调用可能做多个有界 SDO、静止双采样、睡眠，不得在界面线程或 RT 线程调用。调用方拥有并打开 `ICanDevice`，驱动不关闭外部设备。析构和 `Close` 不隐式发帧。`Open` 不使能，直线会话的 `Open` 仅读 1000h、标定与反馈。会话没有跨轴锁、跨轴等待或 NMT。

历史配置可容纳四个节点；只有 `node_count` 前缀生效，必须在 1..4 范围，节点号为 1..127 且不重复。本轮手动会话只配置节点 1；总线是模块-2 的经典 CAN 1 Mbit/s，具体串号由传输层绑定。适配器支持 FD 不代表发出的 CANopen SDO 是 FD。

## 直线会话

`LinearCountsPerMm` 按 E06 第 5 章的实读标定计算：`U/mm = 608F:01 / 608F:02 × 6091:02 / 6091:01 / (mm/电机轴转)`。相对、绝对位置最终按最近用户计数舍入，拒绝 NaN/无穷和 Int32 溢出。默认 4 mm/电机轴转未校准；131072/1、1/1 对应 32768 U/mm，作为测试金标。位置方向由 `direction_sign` 明确给出。

`Review(target_mm,relative,speed_mm_s)` 双采样确认静止及 607C=0，读取标定和 607D 限位，校验配置行程、Int32、607F/6080 限速，再返回目标计数、速度、预计轨迹秒数和运动预算毫秒。估时使用量化后的 U、U/s、U/s²，按静止起步/终速零的三角或梯形轮廓计算；它是主机策略估计，不是实测运动时间。配置行程替代直线模式不适用的主机 1°/会话累计角度限制。

`Execute(review)` 消耗一次性令牌，重新双采样并核验锚点、标定、607C、607D、当前 PP 模式与使能及实读速度/加减速度上限。随后写并读回 PP 轮廓参数，用既有 `MoveTo` 执行 set-point ACK 高低握手；返回仅证明启动事务完成，不证明到位。界面负责输入→审阅→执行两段操作，不能拿一个令牌重复发运动。

`SetRange(minimum,maximum)` 修改当前会话的软件范围，仍须新鲜静止且当前原始计数位于独立 607D 内。范围包含当前位置的判断使用 `position_tolerance_mm`（默认 0.01 mm），允许端点附近的编码偏差；不改写原始位置、端点或软件零点。`Review` 对目标是否位于配置行程内仍作严格检查，不能利用该容差发送越界目标。

`Enable` 要求静止无故障，PP 模式，并先把目标写成实读当前位置后再走使能序列；不会自动故障复位。`Stop` 为快停而非失能；`Disable` 单独执行。`ResetFault` 要求双采样静止与 607C=0，执行一次有预算的复位，不重新使能。成功复位须新鲜失能且无Fault或联合活动报警；活动报警以状态字warning与1001原始类别掩码联合判断，1001和603F均可保留原始记录，不要求写零。复位可清相应运动超时锁存，保持失能，不解除通信隔离。软件零点只存在于本会话，不写 607C/机械零位/保存参数；修改 mm/转会清除零点和审阅。点动等于一次小步相对目标，同样需审阅后执行。

`SetRange(min_mm,max_mm)` 先使旧审阅失效，再要求有限值、min<max、双采样静止、607C=0、当前会话坐标在新范围内，并读取现有 607D 验证其有效且包含当前原始位置。成功只更新 `Config().min_mm/max_mm`，不写任何 OD、不改变当前位置/零点；它是单会话软件行程，不是驱动器固化限位。`Config()` 同时是当前有效 mm/电机轴转的读取入口。范围、软件零点、机械零点或比例变化均使旧令牌失效。

运动到达预算为 `ceil(estimated_seconds × motion_timeout_scale × 1000) + motion_settle_timeout_ms`，默认倍率2、余量2000 ms、最大600000 ms（10分钟），均为可配置主机策略；非法数、溢出或超过最大预算会在启动前拒绝，不把慢速长行程截成较短期限。`Execute` 从启动事务前的单调时间计时。`Poll` 先读真实反馈，以已使能、位置容差内、速度零及 bit10 同时满足为完成；否则到期结束当前轨迹，使审阅失效，锁存 `motion_timed_out`/`last_error=ECommandTimeout`，只尝试一次既有快停。快停结果独立保存在 `motion_stop_error`，失败不覆盖首因；通信已经未知/隔离时不再发帧。到达超时本身不制造 SDO 隔离，不自动失能、复位、重试或重使能。后续读数仍刷新，但公开 `Poll` 持续报告超时；仅显式 `Stop`、独立 `Enable`，或成功完成的显式 `ResetFault`，在命令与真实读取均成功后清锁存，普通读数、失能、旧令牌及再次 Open 都不能清除。观测和快停有有限 SDO 预算，故处理时刻还取决于调用方 Poll 调度，不是独立硬件看门狗。

`SetMechanicalZero` 仅支持 E06 §6.7.4.1 的 method35，以当前位置为机械原点；保留 607C=0、2002 控制选择器、双采样静止、取消检查、SDO 隔离和失能后恢复 PP。成功回读零不证明掉电保持。E06 §7.6 的 2005:18 位置恢复模式与 §7.8 的绝对编码器/电池状态须结合当前设备现场核验，并以用户控制的真实掉电重上电读回取证。此 API 不写 2005:18，不执行 1010 保存、NMT、复位或自动重使能；§7.7 参数保存描述不足以推出 method35 原点的持久化行为。

`SetMechanicalZero` 与底层 `Home` 仅以 bit12 的低→高证明本次回零完成周期；E06 表6-19 的 bit10 是独立的到位条件，其变化不能替代周期证据。启动边沿前 bit12 为低时，允许首次轮询已高的快速完成；启动前 bit12 已高时，须在本次启动后读到低再读到高。最终仍须已使能、无回零错误、bit10 与 bit12 同时为高；`SetMechanicalZero` 还须回读 6064=0，并完成原有失能/PP 恢复。若快速过程的低电平不可观察，原预算内不能证实新周期便返回 `ECommandTimeout`：结果未知，可能已执行，不能称为零位未设置，也不能据此自动重试。此主机证据策略不添加采样延时或推断固件低电平保持时间。

`Poll` 实读状态、位置、606C 与 2006:12 单位选择及 603F。`feedback_us` 是状态、位置和速度采样窗口起点：在 `RefreshCalibration` 完成后、首次读取 statusword 前记录；后续单位及故障 SDO 的等待不会使反馈看起来更新。台架 A 轴的 300 ms 新鲜度门限包含这些后续读取时间。错误或故障使审阅失效；新故障尝试一次本轴快停。陈旧快照不是机械停止证明。主机容差、配置行程和静止判定是软件策略，不是厂家保证。

## 通信不确定性

标准 SDO 的发送后超时隔离保留。同一个会话额外锁存首次底层 Send 失败，之后连清理路径也不再发帧，避免“失败但已上总线”后的自动重试；只读请求也受该隔离。没有自动重开、复位节点或恢复隔离。通信隔离后可能无法通过同总线确认停机，运行时必须显示未知及新鲜度，不能宣称已停。销毁并重建对象不能作为已恢复的证据，外部恢复须由现场操作者确认。

## 框架接入边界

注册能力是 `lift` / `SetLiftPositionMm` / `StopLift`；主框架显式生产名单已提供注册入口，`runtime_enabled:true`、`software_only:false`；生产工厂仍返回 `EInvalidConfig`，不占用模块，真实 Create/owner 接入待 M36 P3e。M11 范围/方向/容差传入直线配置；`reduction_ratio` 有限正数校验后保留元数据，不重复施加到实读 608F/6091 和有效 mm/电机轴转。生产机械映射语义尚待另立任务冻结。

## 验证边界

既有 `test_pmp4010_verified.cpp` 和 OD 文件逐字节不变；八个非毒化测试块不变，另有两条非毒化 USB 旧拓扑期望按新拓扑替换。毒化相关变更及保留的 setup 逐项见 [M13 PMMP 实现记录](../../../docs/硬件手册/PMP4010/M13-直线会话与OD例外-2026-11-11.md)。宿主注入假设备不证明现场电机响应、机械制动、带载、方向或校准正确。本型号模型及 OD 离线测试不执行真实总线、USB、SSH 或 NMT；整轮隔离部署证据另见主报告。

## RT 可达性与原始计数接口

驱动实例和接收队列由非实时边界线程独占；RT 通过预分配无锁队列交换请求与快照。普通 getter 不分配并不允许与工作线程并发共享可变实例。

| 函数 | 可进入 RT | 边界 |
| --- | --- | --- |
| 构造 / 析构、`Open` / `Close` | 否 | 生命周期、配置及 HAL 状态 |
| `ProbeNode` / `SendNmt` | 否 | 收发与完成时序无 RT 保证 |
| `Enable` / `Disable` / `MoveTo` / `SetVelocity` / `Stop` / `Home` | 否 | 可能执行多个 SDO 和状态等待 |
| `SdoRead` / `SdoWrite`、`ReadBytes` / `ReadObject` / `ReadString` / `WriteObject`、类型化读写及状态操作 | 否 | 请求、应答和实例独占 |
| `GuardTransmit`、`Stats` / `Config` / `LogicalBus` / `IsOpen` | 否 | 修改统计或访问所属线程的实例状态 |
| `UnverifiedOdCount` / `OdEntryCount` | 是 | constexpr 元数据，不访问总线 |
| `LinearSession` 的全部方法 | 否 | 多次有界事务、采样和等待 |

`SetTargetPosition` 接收用户单位的原始 Int32 目标；先确认 Operation enabled 并读 `607D:01/02`，越界、限位倒置或读取失败均拒绝目标写。`MoveTo` 只接受 PP 模式并执行 set-point ACK 握手。通用写入口也不能绕过目标限位或 `6040h` 的 CiA402 选择器检查；这些检查可能先发送只读请求，拒绝目标写不等于总线零帧。速度接口区分用户单位/s 与 `SetTargetVelocityRpm` 的电机 rpm，以实读 `608F`/`6091` 换算和 `607F`/`6080` 限制为准；不能把 `counts_per_unit` 当作速度换算链。模式切换、故障复位和回零仍须遵守头文件与实现中的状态、配置和超时条件。

## 帧、错误和有界 SDO

输入与节点配置错误在对应发帧前拒绝；地址由调用方配置，不以手册默认节点代替现场身份。标准层负责 CANopen 帧、应答关联、分段与中止；型号层检查生成的对象宽度、权限、范围以及运动编排。权威条目及引用见 [`od.json`](driver/od.json) 和 [硬件资料](../../../docs/硬件手册/PMP4010/README.md)，未单列子索引、未核对项及无地址的结构条目不能由注释推断为可读写对象。手册出厂值不作为本机参数比对基准；`6073h` 电流单位冲突也不能用于推算已验证的物理电流上限。

SDO 内核、类型化读写和 `ReadString` 使用固定 256 字节 `SdoBuffer`；旧 `SdoRead(vector&)` 须事先 `reserve(256)`，容量不足在发帧前返回 `EInvalidRequest`，失败保持原值。该固定内存边界不证明 HAL 和配置对象没有分配，也不允许事务进入 RT。每次完整 SDO 使用配置的正数超时和单调时钟期限；HAL 错误码向上传播，SDO abort 为 `ECommandRejected`，原码由 `LastSdoAbortCode()` 取得，格式、宽度或 toggle 错误为 `EDeviceError`。`Stats()` 记录收发、超时和失败清理。

事务必须独占 HAL 接收队列：开始时有界清除旧帧，期间可能消费其他 COB-ID，不修改调用方过滤器。CANopen 没有事务 ID；发出请求后超时将该节点隔离，后续 SDO 拒绝发送。只有外部恢复从站及传输、确认旧应答不可能残留后，才能调用 `ConfirmExternalRecovery`；清队列、NMT 或重建对象本身均不证明恢复。清理失败及状态确认均不能证明机械停止。通用分段协议的本地测试也不证明本型号固件支持全部分段能力。

## PDO 传输内核与 SYNC

`km3/canopen_pdo.hpp` 提供固定容量 codec 和 `PdoSession`，型号 `pdo_config.hpp` 使用生成映射和调用方参数。默认映射不是现场读回的替代；生产接线仍关闭，周期 SYNC 保持关闭。启用周期路径前须核对设备映射、传输类型、单位、总线负载和故障策略。历史单台设备的同步消费者观察不证明当前设备或生产者能力；SYNC 生产者能力和现场消费效果须另行证明。

显式运行的 `SyncWorker` 独占 RPDO/SYNC 发送；RT 只提交固定批次和取固定反馈。绝对时钟跳过过期槽，不补发；空队列不重播旧命令。每个 RPDO 必须得到驱动发送完成确认后才能排入 SYNC，`Send` 成功或内核队列清空均不足以证明完成。SocketCAN PDO 专用模式显式启用 loopback、`RECV_OWN_MSGS`，要求 `IFF_ECHO`，并仅接受本 socket 的 `MSG_CONFIRM` 且 ID、DLC、数据匹配；普通 echo 不算。SYNC 自身也须确认，至多一帧未完成；等待时 TPDO 使用预分配缓冲。缓冲满、错误帧、超时或错误确认导致失败；已发送后的失败隔离 socket，周期失败锁存 session 并停止 producer，禁止后续 SYNC 触发半批旧 RPDO。重新启动前须独立处理从站可能暂存的部分批次。

此完成机制当前只有 syscall mock 证据，尚未证明目标内核/驱动的实际完成时序；`candump` 的本机 echo 也不能单独证明物理线帧，现场须结合接口 TX 计数差分及适用的线侧证据。TPDO 不保证每周期齐全；`processed_us` 是出队处理时间，不是总线到达时间，不能证明反馈新鲜度。真实接收时间戳和失联/陈旧反馈安全策略尚待运动集成前补齐。队列溢出有独立计数，统计在 worker join 后读取。调度实现不构成 CSP 带载时序验收；详见 [SYNC 实现报告](../../../docs/硬件手册/PMP4010/SYNC实现报告-2026-10-16.md)。

## M26 台架普通移动死区与拒绝来源

`LinearConfig.motion_stationary_tolerance_mm` 默认0，保持原始count判据；台架单机／多机显式设置0.001mm，仅普通Review／Execute与其锚点漂移使用实时608F／6091及有效mm/转换算的物理死区，上限为0.001mm及位置到位容差的1/10。两次速度仍须0、无在途运动、校准一致；Enable、Reset、机械零及比例配置等保持原count要求。该死区不自动启用生产路径，不改变C ABI／OD或回包／运动超时。

成功观测后的本地条件拒绝保留在线状态，失败码与审阅失效仍保留；真实Read／Write／Send、隔离／RXflood忙等沿原I/O失败路径处理，不按共享错误码猜来源。

### M36 P3e owner checkpoint (local evidence only)

Production registration borrows a generic `BindingAdapter`; its four calls use
fixed mailboxes and cached POD observations. The runtime retains the bindings
through producer seal, final drain and owner join. A dedicated SCHED_OTHER ch1
owner alone calls real `LinearSession(OwnerScheduled)` through `MultiNodeBus`.
Open/Poll only read; explicit approved on_position and stop policies are required
before Enable. Every physical download rechecks the original deadline, both
revocation epochs, live completed 608F/6091 calibration and current observation.
The const Calibration getter is an owner-only value, never proof of a successful
refresh after a failed read. Native Review/Execute consumes configured direction,
mm/rev, speed and physical ramps once. No NMT/reset/zero/configuration operations
are exposed. Approved Stop permits only QuickStop/read/client-abort; an expired
unsent ordinary goal does not gain stop authority.

Sent means the final facade below demux entered the parent IPC call. Native
outer Attempted, parent IPC admission, SDK success and CAN/mechanical action are
different evidence. Stop remains Unknown/Unconfirmed with no_stop_predicate.
Known instances without real feedback return StatusOk plus Missing, not a fake
Valid sample. Samples retain first/last actual required SDO reply timestamps;
max_age is min(instance,300ms). Local explicit fake transport tests do not prove
real SDK/hardware operation or complete P3e/P3f/P3g acceptance.
