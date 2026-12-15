# 多机原生运行时

`multi_bench_c.h` 是独立 ABI1，原 `lift_bench_c.h` 五个 POD 与原两轴入口保持独立。
`multi_runtime.cpp` 支持真实 ID 配置的 1–8 台 PMMP、1–6 台 P65、仅 A 或仅 B；两组都空时拒绝创建。
本轮证据仅为本地 mock 与 ARM 编译，没有连接、探测、部署或运行任何现场设备。

- A 由一个非实时 owner 串行调用所有 `LinearSession`，经 `MultiNodeBus` 分流 SDO、回复和心跳。
  同一 node 的真实隔离写回总线及进程内目标隔离表，不能靠新 endpoint 或新 session 恢复。
- B 由一个非实时 owner 泵入所有 RX，再按 joint 分流。各 `Controller` 只准备候选；
  所有候选使用同一 MSGID，经整帧 Stop/时效检查后准入，一次真实 HAL `Send` 的结果回填所有候选。
  普通槽仅可携带其他关节当前仍获原生许可且字节完全一致的 HOLD；disabled 的 neutral 必须有当前 owner 真实 FD 后严格新健康 disabled 观察建立的独立无输出许可。
  每个 powered joint 都必须有本批显式候选或当前携带许可，构帧与最终准入时间均检查；运动 ramp、
  Suspended、stale、fault、超期未回执槽位不能借另一台的 HOLD 或独立操作继续发送，也不能改填 neutral。
  该 disabled 许可可跨过 100ms 新鲜度窗口，支持四台逐台人工 e14/m15；它只允许原协议 neutral，
  不提升 feedback fresh、失能回执或物理制动证明。FC/EF/新 FD、unsafe/enabled/fault 反馈与传输错误撤销它。
  健康异步相位缺少当前候选只取消本批，不锁死控制器。FC、FD、EF 不进入可重发缓存。
  全 powered 工作集都有显式 FD 候选时仍可从未知初态准入。未登记 powered joint 使工作集无效。
- 实际 USB 路径沿用一个隔离 helper 和独占物理设备；mock 创建不构造 SDK、socket 或 helper。
  物理设备身份与现场配置须在明日设备上独立核对，离线测试不能建立这些事实。

每组 review 冻结真实 ID、相对输入解析后的绝对目标、每台速度、原生 review 和配置代次。
只有所有成员成功后才发布 `review_ready`。失败也发布对应 `completed_ticket/error`。
执行仅消费同一非零、会话唯一票据一次；队列在同一锁内全入或全拒。
A 的 wire 仍为逐台发送，发生首个失败后禁止后续成员起动；已准入且通信明确者只调用原有快停一次。
B 一张 aggregate 帧共享准入。失败发送可能已经到达硬件，保留 Unknown，禁止自动重试或复位。

纯 `invalidate` 只撤销未消费的审阅权，帮助、切换列表等不会取消已消费的组执行。
改变范围、比例、零点及重新审阅的请求在组执行期间拒绝。Stop 或 Close 才撤销尚未准入的后续目标。
A 的一次原生 `Execute`/`Poll` 为有界、非抢占事务；Stop 在它返回后及下一成员开始前生效，
不能声称逐 SDO 抢断。B 在最终整帧准入点检查全工作集 Stop；之后的 Stop 不能撤回已准入帧。

A 逐台完成启动事务后，在同一 owner 内维护已经启动成员的反馈，再进入下一成员。
维护前先检查真实反馈年龄与错误，继续使用 300 ms 边界；单次事务自身超过该边界仍失败，
不通过刷新时间戳掩盖陈旧。维护失败或 Stop 会阻止后续成员启动，已准入成员沿用一次快停。
参数数据日志使用缓存锁内取得的稳定快照，在锁外格式化和写入，避免调用线程排队参数时与日志读取竞争。

P65 的组完成不采用主机 setpoint 代替实际位置：必须有本次 HAL 起动尝试之后的新严格普通匹配回复，
实际角度落在冻结目标的原生 tolerance 内、轨迹结束且满足原生 400ms 稳定观察。
到位预算为 ceil(2 × 原生预计秒数 × 1000) + 2000ms，上限 600000ms，审阅时超过上限直接拒绝，不截断。
每台从首次真实候选准入计时；稳定在错误位置仍保持 Sent，超时为 Unknown 并调用既有 HOLD 快停一次，
不 FD、不重试。操作与 data 日志保留目标、实际误差、到位 deadline 和最终结果。
本地正例为 6 台实际反馈到 0.5°（显著超过 0.1° tolerance）；负例回正确 MSGID 但固定在 0°，
主机 ramp 结束后不能 Confirmed，并在有限预算结束为 Unknown。

A 的新鲜度仍为 300ms，B 仍为 100ms、原周期 10ms，不随数量放宽。
缓存查询根据实际反馈时间重新计算 age，不调用 HAL。组审阅正常保留 30s；正常 Poll/HOLD 不撤票，
真实 anchor、配置、故障、报警或新鲜度不满足时不会给执行准入。A 速度由当前原生 `Config()` 的 mm/转
把旧 `km3_lift_multi_review` 的 motor rpm 转换为 mm/s；新的
`km3_lift_multi_review_linear_mm_s` 只接受 PMMP（model0），相同 ABI1 request 的 speed
明确是 mm/s，直接送原生 Review，不先做 rpm 换算。客户端必须检查独立
`km3_lift_bench_linear_speed_abi_version()==1` 及新导出，不支持时拒绝 A 审阅。
每台按自身 live 标定生成线上的速度单位，所有既有限速、位置上限和超时仍由原生审阅检查。
范围与校准成功后才从原生有效配置读回。所有旧 POD/ABI1 和 P65 deg/s 契约不变。

成员 `review_input_speed` 保留使用入口的输入，`review_speed` 在 A 始终是 mm/s。
操作日志同时记录数值、`review_speed_unit`、冻结的 `review_input_speed_unit` 和本条
`request_speed_unit`；执行/Stop/ACK 的请求速度标为 `not_applicable`，不会改变冻结的
审阅单位。尚未审阅的输入单位为 `unknown`。

P65 打开后可以完全静默。创建不会自动 FD，也不使用 Discovery 的陈旧状态作控制依据。
`acquire_p65_disabled(ticket, 2)` 是明确承托双确认的全 powered 工作集 FD，一次 aggregate 完整覆盖全部成员，
不依赖初始反馈。只有各成员新接收的 fresh disabled 观察都到达才成功；缺少或部分回复有界结束为 Unknown，
FD 不重发，MSGID0 不提升为因果确认。逐台 e14、m15 不会 FD 其他 enabled 关节。
机械零逐台执行，A 保留 method35，B 保留 ABI112 FD/严格 EF 结果；不会默认组零点或自动使能。

Close 首先受理 Stop，保留 enabled P65 的 HOLD owner。逐台 d 或明确全组 D 后，根据新鲜静止或原生保留的
失能退出观察允许正常 Close；否则显示 Unknown。双确认 `release_unknown` 只释放通信资源并 join owner。
健康 A 必须 disabled 且无运动；唯一 A 例外是 `transport_uncertain`，只来自真实原生传输隔离或 SharedFailure，
此时底层已禁止后续 TX，可保留最后 enabled/moving 状态而退出。普通参数错误、报警或 stale 不构成该例外。
B 通常必须已有真实 FD 准入且无剩余 host action；FC 失败产生的驱动逻辑屏障不能冒充 FD。
唯一 B 例外是本会话整个 B 通道的 HAL Send 尝试次数为零、没有 producer/capture/host action，
可双确认退出纯观察资源。失败发送也计入独立尝试计数，不能用成功 Stats.tx_frames=0 绕过。
该例外没有自动 Close 成功或物理停止含义，外部电机可能仍在运行。所有队列、processing、Stop 和未来起动必须先结束。
另有严格的异常资源回收例外：原生 owner 已抛异常、永久 fence，统一 HAL Close 尝试已经返回（成功或失败），
owner_finished 且无任何 queued/host producer 后，双确认 Unknown 释放可只回收该 owner 的对象与线程。
内部独立 `exception_cleanup_finished` 标志不能由普通参数错误、stale 或仅协议 fence 建立；其他健康 owner 仍逐台满足原退出守卫。
该例外保留最后 enabled/moving、未准入 FD、MSGID、操作序号与首因/cleanup_error，不额外 Send 或重试 Close；
清理返回错误时物理关闭仍为 Unknown，不能称已安全停止或正常关闭。Close 阻塞未返回时始终拒绝释放。
隔离 PMMP 可能继续运行或保持；结束通信不等于停止。正常 Close 在状态守卫满足后先请求 owner 退出并返回 2002；SDK Close、日志收尾均在 owner 完成，
后续 Close 只在所有 owner 已结束后 join 并发布 resources_closed，调用线程不等待 SDK。
SDK Close 出错保留 Unknown，不返回正常成功。正常和异常 owner 出口都由 owner 在缓存锁外调用一次 HAL Close；
关闭完成前不发布 owner_finished。异常先锁内 fence，终结已受理请求与 ACK 日志队列，保留已发 MSGID、
真实 FD 准入证据和操作序号；活动 zero/capture 的未来 host producer 本地终结为 Unknown，不补发、重试或清隔离。
异常收尾不再调用可能抛异常的日志路径，帧日志异常也不能穿越 noexcept 导致 terminate。
清理期间新 mutator 被拒，缓存仍可查询；已结束或失败 owner 的新 ACK/STOP 也明确拒绝。
STOP 发布、member STOP 消费和最终 quit 准入共享组锁；已受理但未终结的 member STOP/processing 均阻止 Close，
因此 Close 不能吞掉成功受理的 STOP。一个 owner 异常不会自行关闭另一健康 owner。
正常节点已准入的只读事务可能在 join 前完成，
隔离节点禁止任何新增 TX。原两轴 ABI 的退出条件没有改变。

原生日志为 `A/frames.jsonl`、`B/frames.jsonl` 与各 `A/id-真实ID/`、`B/id-真实ID/` 的
`operations.jsonl`、`data.jsonl`。日志记录原始 bytes、操作/票据/代次/有效目标、参数、错误、阶段、
反馈 age、HAL 首次准入时间与 skew、Stop 请求及实际发送时间、FD/EF 零点阶段。
逐机 data/operations 还记录 pending MSGID、严格匹配回复数/时间、稳定样本/窗口、host action 与
`carry_authorized/carry_checked_us`。carry 字段是该 owner 最近一次实际整帧准入计算及其时间，
不代表缓存查询触发了新许可计算；其他诊断字段直接来自本次已复制的 POD 快照。
`start_observed` 和时间戳仅表示主机 HAL 尝试/准入，不是电机物理起动或机械同步。
文件 IO 不持 admission/cache 锁；日志写入失败可见并禁止新运动，不自动卸力或重发。
永久 JointBus RX 分流故障只做一次本地取消并终结 queued zero/capture 为 Unknown，禁止未来发送；
不会因 bounded flood 的暂时 Busy 作永久取消。已发送的回复账本保留 Unknown/MSGID，永久 fenced
owner 没有未来 host producer。未登记 powered joint 或坏协议需要外部人工干预，不能称新鲜安全退出；
如果本会话 B 尚零发送，可使用上述纯观察例外，曾发送但没有实际 FD 时仍禁止 Unknown 释放。

本地独立测试入口为 `test_lift_multi_runtime`。`CreateMultiRuntimeForTest` 与边界 hooks 只做离线依赖注入，
不改变生产 factory 的设备身份与独占准入。故意不可释放的失败 FC mock 用
`DestroyMultiRuntimeForTest` 收回夹具；只有测试 factory 且 mock==1 的句柄能使用，普通 C ABI 创建的
句柄会被拒绝。它只析构注入 mock，不伪造 FD、状态、成功回执或正常资源关闭；不向 Python/JSON/脚本暴露。
证据根目录为 `/home/zakiu/km3-artifacts/M23/group-runtime/`：逐门禁 argv、exit、完整输出、hash、
失败重跑记录及 `traces-*` 原生轨迹。设置 `KM3_LIFT_MULTI_RUNTIME_EVIDENCE` 会保留成功和 Unknown 夹具日志；
未设置时，成功完成关闭的夹具清理自身临时目录。

M24 的异常/生命周期和整帧携带回归证据位于 `/home/zakiu/km3-artifacts/M24/runtime-fixes/`。
保留修复前失败、迭代失败与最终 Host/ASan/TSan 的 argv、exit、完整日志和 mock 原生轨迹；
M23 的历史证据继续保留。全部为离线依赖注入，不建立现场设备或运动验收事实。

## 手动恢复与设备报警缓存（M26）

动作5在PMMP上仍为显式失能复位，在P65上为厂家规定的单次FC重新使能恢复；P65要求confirmations=2，0/1在准入前拒绝，无FD/EF。每个member保留动作5的独立completion/result，恢复期间保持pending/busy，Stop优先取消，异常owner也将动作5结束为Unknown。P65恢复可从陈旧缓存发一次明确授权的FC，只有本次窗口的新安全使能观测才准入HOLD，首个普通Control严格匹配后才给动作5成功；FC本身StateObservation的Unknown诊断继续保留。

`km3_lift_multi_fault_status(handle,model,id,out)`返回FaultStatus ABI1的64字节缓存；设备状态、主机提示与传输隔离分开，不把历史603F非零当当前故障。新增PMMP1001只读采样，无对象字典/参数修改。显式动作5成功且无当前设备/传输错误才确认本台主机提示；普通ACK只确认提示，不能清电机故障。测试专用mock动作12：A value1为warning+1001活动错误+历史2312，value0保留硬Fault；B value0为故障位，显式恢复FC后mock解除；非mock仍禁止动作12。
