# TS5009-36B 驱动与台架边界

本目录实现 TS5009 私有经典 CAN 的纯编解码及非实时事务控制器，归属逻辑总线 `can-2`。
协议来源为[原厂资料入口](../../../docs/硬件手册/TS5009-36B/README.md)及其中的逐字摘录。
反馈能力只在该入口声明；型号、方向、减速比和回包 ID 的文档证据不替代现场证据。

生产注册保持 software_only=true、runtime_enabled=false，factory 恒拒绝；不接整机运行时，
不修改冻结 driver API、中央节点配置、服务、CANopen 标准层。

## 接口与职责

- [纯编解码](driver/ts5009_36b_protocol.hpp)：固定大小值对象，无 IO、锁、动态分配。
- [事务与安全闸](driver/ts5009_36b_controller.hpp)：单个 Controller 独占一个 ICanDevice；
  同步阻塞、单 owner、非 RT。详见 [契约](CONTRACT.md)。
- [离线兼容接口](driver/ts5009_36b_driver.hpp)：保留既有离线快照及冻结四入口，动作恒拒绝。
- [协议事实](driver/protocol_facts.json)：来自本轮原厂事实账本，文档核准与现场证据分轴。

台架通过 Controller 调用 C++；Python 不发 CAN、不编码、不换算单位。Controller 不自行
打开/关闭接口、不改过滤器、不改变位速率、不恢复 bus-off、不重启服务、不创建线程。
调用者配置并打开 SocketCAN HAL，HAL 的本机 loopback 必须关闭；本控制器不把这一设置
当作同 ID 回复可信的充分条件。

## 可发送范围

Controller 安全刷新读 9A、9C、8C10、92；完整刷新再读 90、94，采集完整运行状态。
PID（30）、加速度（33）和最大扭矩（37）参数读取暂缓，不作为启动、刷新或动作前置
依赖，也不自动发送；纯 Codec 参数读取/解码及原始快照字段保留，37 不解释未核实布局。
未采集参数样本均无效，默认零值不能当作有效全零参数；不新增主动参数读取 API。
已发送读取的超时隔离规则保持不变，90/94 或安全读取失败仍终止刷新并隔离。
现场有证据且闸满足后可 A4 受限点动、88 开启、8C 放/刹；停止只用 81。
纯 Codec 另保留协议中的非参数控制编解码用于离线验证，实际发送只能走 Controller 的
受限 API。不存在任意 raw 命令发送入口。

19、91、31、32、34、38、95、80、9B 从任何公开编码路径均不可产生。
旧 WritePid/WriteAcceleration/SetCurrentZero/WriteZeroOffset 签名保留但恒拒绝。
38 在原厂命令清单中是最大扭矩 RAM 写，不能用全零载荷冒充只读。

## 单位与边界

运动 API 接受电机轴 raw：1 raw = 0.01°；限速 dps 为电机轴度/秒。
raw 增量不再乘 direction；方向配置仅用于 C++ 的输出轴换算。
ratio=36 时，3600 raw = 电机轴 36° / 输出轴 1°；18000 raw = 180° / 5°；
162000 raw = 1620° / 45°。原厂 A4 黄金样本的目标是 162000 raw，不能误标为电机轴 45°。

每次点动 |delta|≤18000 raw，每节点预算可收紧，全 Controller 会话累计≤4608000 raw。
速度硬上限 72000 dps，但 A4 两字节字段额外要求≤65535；先校验 uint32 入参再编码。
18000dps指令的默认200%瞬时阈值36000dps超过int16反馈可观测绝对值上界32768，
无法靠该字段触发此档默认瞬时阈值；字段饱和/回绕行为未知，不宣称全程峰值或全速保护覆盖。
每次运动前强制重新读取安全四项；缓存只用于先验拒绝。发帧失败也不退预算。

反馈采用配置容差：速度绝对值≤`stationary_speed_dps`（默认20dps）且两个新鲜完整
Safety周期位置差≤`arrival_tolerance_raw`（默认100raw）；自然到位还要求两次目标误差
均在位置容差内。0值可选严格诊断；确认表示“容差内稳定”。超速默认瞬时严格>200%
立即停止，连续新鲜Status2严格>120%达200ms停止；回落清计时。四项可配置范围和
缓存/ACK规则见契约。默认是软件策略，不是厂家认证，也不扩大行程或发送范围。

## 验证

上层提供 header-only km3_driver_api，包含 device/include 与 common/include，设置
KM3_BUILD_TESTS、enable_testing 后 add_subdirectory 本目录。驱动静态库启用 PIC，可供
独立台架共享库链接；默认时钟使用标准库 steady_clock，无额外时钟链接依赖。

CTest 分为 ts5009_36b_golden、ts5009_36b_semantics、ts5009_36b_controller。
黄金期望字节手写，不由 codec 生成。四条原厂非零 9A 与一条 A4 回复分开列；
第 5 条 9A 在原厂材料中缺失，不补造。92 边界向量明确为手工推导的合成向量。
本机 mock/编译均不等于现场通信、抱闸或运动验收。
