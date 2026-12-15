# p65max_s

机身抬降电机 B，逻辑总线 `usb-can-1`，借用 `ICanDevice` 的 CAN FD 能力。
型号专有协议与持续位置保持在 C++ 实现；不依赖 CANopen，不包含其它型号。
手册反馈能力的唯一声明见 [手册 README](../../../docs/硬件手册/P65MAX-S/README.md#反馈能力)。

`driver/p65max_s_protocol.hpp` 提供无 IO 编解码，`driver/p65max_s_driver.hpp` 提供
单 owner 的 Controller。台架每轴独立线程调用 Tick，界面通过运行时队列发请求、复制 State。
M29 起统一为原生位置控制：Review/Execute 均以最终量化 `Pcmd`、实际接收反馈及
实际编码的 Kp/Kd/Tff 计算预测扭矩，超过用户预算明确拒绝，不缩步、不调增益或门限。
首个运动 Control 已是最终位置，后续周期重复同一 Pcmd，`Vcmd=0`。
`SetSpeedDegS` 仅保留源码兼容并明确拒绝；协议速度字段是阻尼目标速度，不是位置限速。
旧 max_step/max_speed 参数保留配置兼容及可选实测速度保护，不推进主机位置轨迹。
目标已发与物理到位分开：Move 直到新匹配反馈在量化目标容差内且速度为零邻码；
随后以既有默认400ms位置稳定窗口确认到位。MSGID0不能完成到位观测。
`native_arrival_timeout_us` 为显式可配置观察上界，默认30秒、范围1..600秒；不是ETA。
目标预测超限、实测保护、超时、过期及故障均保留终态，Stop仍锚定实际反馈持续HOLD。
旧TrajectoryLimit诊断保留、缩步标志与计数不再产生；新增NativePosition缓存见台架头文件。
Tick 只轮询 Receive(0)，每次最多32帧、最多1次发送；没有内部等待、线程或重试。
底层 Send/Receive 本身的阻塞上界不由 Controller 保证，见六叶树说明。

公开接口：Enable、两次确认的 Disable、ReviewTargetDeg、SetTargetDeg、SetSpeedDegS、
Stop、SetSoftwareZero、两次确认的 MechanicalZero、Tick、Snapshot。
新增两次确认的 `MechanicalZeroWithCapture`：必要时单次同关节 FD，再从新鲜安全
失能状态发一次 EF；已有新鲜安全失能观测可直接 EF。该流程不发送 FC/HOLD/轨迹，
Stop/Close 可取消未准入帧，已准入帧结果可能未知且不重试。旧 MechanicalZero 保留
仅直接 EF 的语义。两种 EF 都要求严格 MSGID、安全失能、`abs(v)<=0.01rad/s`、原扭矩
限值，以及读回位置在一最大编码格内，才确认当前零点并更新会话坐标。
`State.zero_operation` 保留异步阶段及独立 FD/EF 结果；EF 成功不证明物理停机，
CAN EF 的掉电保持仍未实测，完整条件见 CONTRACT。
Review 不发帧，Execute 重新校验新鲜度、故障、量程及协议范围。
首次使能后的运行目标锚定反馈；Stop 将新鲜反馈当前位置变成持续 Kp/Kd HOLD，绝不转换为 FD。
Stop 有已经发出的事务时等待该反馈或应答期限；故障/过期无法保证 HOLD，快照报警。
普通反馈也只能在发送后、固定期限前严格匹配；相等时刻或迟到同 MID 不确认、不刷新
反馈/匹配计数/稳定窗口。Move 超时停止流并保留 Unknown，不从迟到位置重锚。
已有合法 HOLD 则保留原目标，后续仍按新鲜度/故障/扭矩守卫用新 MID 持续保持。
普通 MID0 仍仅更新状态，不恢复超期轨迹。
特殊 EF 仅在失能、静止、新鲜状态并两项确认后可排队，发送前再次检查。
默认 `Config.special_reply_policy=StateObservation`，`Strict` 可显式选择。用户批准范围为
各台设备、空载、带载和生产控制；不设单台/端口白名单，生产 `runtime_enabled=false`
不因此打开。仅 FC/FD 可在当前接收窗口内采纳同关节、安全的非匹配状态并以 Unknown
退休后续行；状态的主机接收时间不证明其在发送后生成，也不是因果 ACK。EF 不兼容。
普通角度 MSGID、超时、限位、扭矩与隔离约束、默认 Kp3/Kd1 均保持有效。

用户要求默认 `Config.feedback_speed_guard_enabled=false`；实测速度超出
`max_speed_rad_s` 不再触发停机，值仍完整上报。`max_speed_rad_s` 不提供原生位置限速；
显式设true可复现旧保护。Enable/Review/采集/Tick等使用同一反馈速度策略，普通严格
匹配计数按此策略判断。机械/软件设零仍要求实测静止，扭矩/故障/超时/MID/限位/取消
守卫保留，生产 `runtime_enabled=false` 不自动开启。State 报实际开关，台架B每条
状态/操作日志从State记录该JSON布尔与实测速rad/s；不扩既有三个POD ABI。

`State.phase` 是最近一次线帧的匹配结果，Confirmed 不等于物理目标到达。
`special_command/special_phase` 独立保留最近实际特殊命令结果，普通 Confirmed 不覆盖
特殊 Unknown；`capture_disable_phase` 保留独立 FD 采集结果。`observation_source` 表示
最近已采纳 RX；`special_observation_source/count/msgid/mono_us` 保留最近兼容非匹配特殊
观测，累计计数不表示当前命令已获 ACK。`matched_reply_count/mono_us` 仅记成功普通
Control 匹配；`disable_admitted` 是 FD 准入屏障，不代表机械失能或静止。台架通过独立
只读诊断 ABI 1 缓存并记录这些字段，保留原控制 ABI 2 1704/200字节布局。
`State.trajectory_active` 表示原生目标尚未观测到位；`feedback_motion` 保留速度是否非零，原始
速度始终如实显示。只有健康普通 Control 匹配、非 Move、速度在零点正负一个编码格内、
位置编码完全不变、连续至少三个不同时间样本且默认400ms，才形成新鲜的
`stationary_observed`（位置稳定观测）。窗口由位置/速度量化推导，见 CONTRACT。
此时相邻零码的非零速度不再使 `moving` 恒真；精确零码保留原有显示行为。MID0、特殊
旧帧不能建立窗口；位置变化、故障、接收错误、样本过期及新轨迹均不能继续声称稳定。
软件稳定观测无法排除量化以下的运动，不证明物理停机或刹车。
显式 FD 后可封存同位置健康失能观测最多400ms供立即关闭；不伪造持续新鲜反馈或
FD ACK。独立 Motion ABI1提供观测和资源退出状态；过期后的双确认未知资源释放仍保留
特殊 Unknown，详见[台架说明](../../tools/lift_bench/README.md)。

LiftOptions：校验 present、deg量程、正容差、正 reduction_ratio、direction ±1；
本轮角度直接对应模组输出端，未定义 reduction_ratio 的生产换算，保留元数据不乘除角度。
会话软件零点影响显示和目标换算，不发送 EF。

注册为 lift，操作 SetLiftPositionDeg / StopLift，runtime_enabled=false。
生产工厂主动拒绝创建：M13 不接生产传输管线，台架直接复用 Controller，运行中的 km3 服务不占 USB。
构建目标 `km3_drv_p65max_s`，测试 `test_p65max_s`；由根集成负责挂入主 CMake。
测试源在 tests/，可用宿主、消毒器及 ARM 交叉编译，不链接真实 SDK。
多关节只读 `CarryAuthorization` 为当前允许 HOLD 的普通槽提供许可；聚合 Build 及
最终共同准入 ValidateCarry 必须核对全部非候选 powered 槽，无许可时整帧 Busy，
不以中性槽替代已使能轴。只有本 owner 真实 FD 后新收到健康失能观测，才有独立的
失能中性槽许可；严格匹配、安全失能且零位正确的 EF 成功读回也可建立该许可，
使 m15 完成后其它轴能继续正常 HOLD。它只允许中性槽，不能重放旧坐标 HOLD；
可跨普通反馈年龄供人工慢操作，不延长 fresh、不确认 FD/刹车。
新特殊准入、enabled/故障/超限或收发错误撤销，重连不保存。已使能携带仍要求新鲜健康
当前 HOLD或已经发出的同一原生最终目标，候选共享一次实际 Send 结果，不对携带轴伪造 Sent/Confirmed。
完整边界见 [CONTRACT.md](CONTRACT.md)；厂商协议数值见 [事实表](../../../docs/硬件手册/P65MAX-S/协议/事实表.md)。
