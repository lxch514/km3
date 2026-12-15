# TS5009-36 C ABI 台架库

仅非实时独立台架；不接运行时或冻结 driver API。基础 ABI 和各独立扩展的生产导出见 `ts5009_bench_c.h`。
Python 只调用该 ABI。配置、协议编解码、事务、安全状态、单位转换及发送审计均在 C++。
所有调用必须由创建线程串行执行。JSON buffer 查询只复制缓存，不重复硬件动作。

正常只读会话退出不发送停止、抱闸或运行命令。显式交互会话退出首先对所有配置节点
尝试 `0x81`，然后独立读状态/速度，必要时尝试恢复最初可信抱闸状态。发送成功仅指
HAL 接纳。退出优先观察活动节点，连续两次新的 Safety 周期确认速度与位置差在配置容差内，
再按下述契约恢复抱闸；任一 Safety 周期失败/返回故障即中止后续周期、其它节点普通读与
抱闸写，只保留停止与非零结果。非活动节点的既有 Safety 契约可在发现故障后完成该周期
4读以保留完整故障快照，不宣称首个9A故障后零读。
初始/最终位置或运行态未知、未恢复均返回非零；位置复原使用该节点 `arrival_tolerance_raw`。
`0x88` 后禁止用 `0x80` 恢复关闭态，状态差异保留在退出 JSON。退出不会自动移动回起点。

C++ 用固定数组记录每次 ABI 操作的实际 Send 尝试：原始帧、单调时间和 HAL 错误。
容量128，其中8槽保留给停止；溢出拒绝未审计发送、锁止并尝试停止。快照/日志的
`tx_audit` 是 HAL 接纳证据，不证明电气发送、设备收到或物理停止。

构建（根会话协调顺序，不能与其它构建矩阵并跑，最多 `-j8`）：

```sh
cmake -S device/tools/ts5009_bench -B build-ts5009-bench -DCMAKE_BUILD_TYPE=Debug
cmake --build build-ts5009-bench -j8
ctest --test-dir build-ts5009-bench --output-on-failure
```

ARM64 交叉构建使用绝对工具链路径和 Release；ARM库不能在x86宿主执行。
统一lift台架构建同时加入本目录；全工程通过target guard避免重复加入。单独构建仍可用于原生测试。
生产库不编译 `KM3_TS5009_BENCH_TESTING`；独立测试目标才启用受限分配故障注入和发送计数，
验证发A4后异常与退出首节点前/节点间异常仍执行停止。它不是生产控制入口。

节点 JSON 可选 `motor_state_profile`（默认 `pdf_00_10`，00开启/10关闭；替代
`firmware_20_30`，20关闭/30开启）与 `state_profile_evidence`。替代组必须有非空
证据；不自动检测、不混用两组，不假定两台的实际固件版本号。
`field_verified` 可标注 `motor_state_profile` / `allow_identical_read_responses`；标记不会
绕过证据验证。快照保留 raw 9A，并由 C++ 给出 motor_state_known/motor_enabled/中文状态。

同形只读回复默认拒绝。显式 `allow_identical_read_responses=true` 必须配非空
`rx_origin_evidence` 和可信应答 ID。会话仅拥有 SocketCanDevice(endpoint,false)，该 HAL
禁本地回灌且不接收自身帧；该代码契约限定 opt-in，不代表现场电气来源已验证。
MockPeer 的传输声明只证明模拟。普通同形只读 opt-in 不允许 `A4`/`88`/`81` 控制回显。
配置视图与 JSON 日志保留有效默认值、策略和证据。

抱闸写另有独立配置：`brake_ack_contract_verified=false`、`brake_ack_evidence=""` 为默认。
两字段必须成对提供：true 配非空白证据，false 不配证据；启用还要求可信应答 ID、
`NoLocalTxReception`，以及操作者独立确认独占串行 unicast 总线、节点按原厂 p8/p9
每请求仅一帧回复。来源证据仅保证当前 HAL 的无本地发送回灌，并不核实外部 CAN 参与者；
现场配置不能因为要测通而自动启用。合同未核实的 `SetBrake` 在任何 TX 前拒绝；
这种纯写前拒绝不伪造新状态，也不隔离先前可信独立只读状态。已有刹住状态仍拒绝运动。
启用时先置抱闸未知/taint，再发送写命令并单独消费目标一致的写 ACK；ACK 本身绝不作为
释放观测。之后才发送 `8C 10` 独立读取，状态有效且与目标一致才清 taint。
写 ACK/读超时、发送失败、状态未知/不一致都隔离节点、禁止后续运动，不重试、不 flush、
不靠睡眠冒充来源证明、不清故障。协议无序号，契约之外的任意重复/迟到重复或外部注入
无法普遍消歧；代码与测试不宣称识别所有重复帧。MockPeer 显式使用独立模拟契约，
实际产生写 ACK 与后续读回复，不能当作真实现场证据。

到位容差 `arrival_tolerance_raw` 为电机轴 raw，默认100，范围0..3600；0为严格目标值。
它用于两次目标误差、相邻位置差与退出姿态比较，不放宽运动预算或软限。
`stationary_speed_dps`默认20，范围0..100，0为严格零速。`motion_active`只有在命令后
连续两次独立完整Safety周期速度绝对值均≤该值、相邻位置差≤位置容差且各自目标误差
在容差内才清除；前候选须在`max_preflight_age_ms`内。Stop后不要求原目标，但仍需
两次同样的容差内稳定观察。A4 ACK和旧缓存不能作为到位观察。退出报告兼容字段
`physical_stop_observed`表示此容差内稳定，新增`stability_observation`明确呈现该语义，
不宣称绝对静止。

`overspeed_instant_percent`默认200（101..400），速度绝对值严格超过指令的此百分比
即停止；`overspeed_sustained_percent`默认120（100..瞬时值），连续新鲜速度严格超过
该值达`overspeed_sustain_ms`默认200ms（1..5000）才停止；回落清计时。仅新9C或A4
ACK推进，缓存查询和旧9A不推进；新动作/Stop/稳定结束/隔离清计时。四项有效默认值
均在节点行和`configuration`中可见，均为软件默认而非厂家认证范围。第二周期结束时同一时刻复核两周期新鲜度和顺序，
前一次有效快照不能在等待后当作仍新鲜。18000dps的默认200%瞬时阈值36000dps超出
int16反馈绝对值上界32768，该档无法由该字段触发此瞬时阈值；饱和/回绕行为未知，
不宣称全程峰值或全速保护覆盖。

本台架交互会话（含mock）`reply_timeout_ms` 限制1..200，201及以上拒绝创建；只读
保留1..5000。Safety仍4读，Full仍6读，30/33/37不读。每笔200ms时Safety的Receive
等待预算最多800ms，另有HAL发送、日志、调度开销；同步owner处理停止键可能等待当前
事务结束，软件`s`不是可靠硬急停。Stop仍只有一次81 Send，不做前读/重试/等待ACK。


输出轴运动扩展通过 `km3_ts5009_bench_output_motion_abi_version()=1` 握手。
`validate_output_motion` 纯校验、不发帧；`move_output` 每次重做原生安全刷新与完整预算。
absolute仅0相对/1绝对，单位为配置方向下输出轴度、正值度/s。相对0只用于速度校验，
不赋予move0成功。绝对delta在同一次新鲜安全读取后计算，Python不根据旧快照推算。
快照 `motion_target_output_degrees`/`origin_output_degrees` 由原生换算。
独立PIC副本包含Controller/协议/SocketCan/Clock，生产DSO不带测试注入导出。
统一界面的TS专用owner串行执行create到destroy，UI只读发布缓存。

受管单台或组运动时，统一台架通过 `km3_ts5009_bench_peer_sample_abi_version()=1` 和
`km3_ts5009_bench_refresh_peer_sample` 逐项读取旁台；一次最多一项，且活动台安全读、停止和收尾优先。
`peer_timeout_node_mask` 的第 `ID-1` 位表示该旁台曾在这个专用读事务中超时；`peer_control_locked`
表示新控制已锁止，区别于全会话 `control_quarantined`。正常更新界面仍依据各字段自己的接收时间。
会话日志里的 `peer_sample` 记录本次节点、字段、错误、原始样本及 `tx_audit`。读超时保留旧样本的
时间和失效标记，从未收到该字段则为 `null`；无需为一次旁台读重复写入所有节点的快照。
详细时限和故障处理见[驱动契约](../../drivers/ts5009_36b/CONTRACT.md)。

统一台架通过 `km3_ts5009_bench_maintenance_abi_version()=1` 识别三个新增动作，复用原有
`km3_ts5009_bench_action`。清错以独立状态读回为准；机械零回包只能确认设备回复，不能证明掉电保持。
尝试写机械零之后，本会话禁止该节点运动、使能或释放抱闸，退出也不为恢复初始状态自动释放该节点。
会话零仅在 C++ 中变换输出轴位置和绝对目标坐标，物理 raw、原始起点及限位不改。只读会话不接受上述动作。
