> 当前005：默认CLOSED；继承以下固定接口和安全/预算合同，唯一新行为是共享导航的源码绑定与已验证当前页noaction。旧阶段号及历史测试数只作历史说明。当前118项本地fake和8项运行冻结见README.md、validation-local.json、source-freeze.json；无005实际授权或现场执行。


# 正向控制样本的 watchdog 安全停止：验收合同修正

仅修改本目录的验收工具。生产runtime、旧负向工具、historical raw21日志与Root独立证据均未改。所有实际调用仍 **CLOSED**；此次结束后交新会话审核/执行，不在此上下文做现场动作。

旧的正向 `submit/dispatch/stop=1/1/0` 期望错误。原 runtime_pipeline 成功HostSubmit后，即使output字符串0，也调用 `ControlIntent(channel,true,now)`；rt_bridge.hpp:94–108因此装载direct command watchdog。SafetyMonitor::SetChannel 对重复同通道不刷新计时；TCP HEARTBEAT只维护runtime.cpp的TCP last_received，不续命令租约。watchdog epoch变化后，runtime_pipeline::StopAll 对两个 stop_policy_approved 实例各增加一次stop_request_count。验收不能以heartbeat掩盖该动作，也不能接受任意stop增长。

当前合同为：正向同epoch before三样本计数稳定，唯一valid0的ACK/confirmed反馈RESULT成立，submit和dispatch各恰增1；等待原guarded direct watchdog生效后，after三样本必须在同一settled值，stop恰增2，对应固定两个已批准软件mock实例。只有此时才冻结anchor。随后四个负向的每组before/after三样本、跨场景anchor和submit/dispatch/stop全部必须零增量；0/1/3次正向stop、负向任何stop增长都拒绝。

实现保持同一正向TCP连接：收到ACK+RESULT后不再发任何帧，在**原有总3秒接收预算内**等待 `watchdog_direct_us + status_interval_ms*1000`；之后才shutdown/close并核对原direct_online/direct_offline cleanup。如果剩余原3秒不够完成等待就失败，不延长接收上限、签名TTL或添加重试。等待本身不是续租。后置仍只调用一次既有observer取3行，总计10次/30行没有增加。

正向receipt保存 pre_send/receive_start/result_received/等待目标与结束的board CLOCK_MONOTONIC微秒，以及before最后与after第一行的实际device_monotonic source时间。离线验证重新计算 `after_first-before_last` 和 `after_first-result_received`，两者均须≥实测guarded watchdog_direct_us；核对等待目标、原3秒deadline、socket open wait完成、每一after行稳定和精确2次stop。没有仅凭sleep或声明delta接受。完整原样counter行仍保留。

## 配置与默认来源

preflight board现在从**实际固定SHA配置字节**提取 network.watchdog_direct_us/watchdog_relay_us/status_interval_ms。字段存在则必须正整数，明示origin=`network.<field>`；字段缺失则origin=`immutable-source-default`。null/错误类型/未知改值拒绝，不把缺省伪装成配置显式值。当前plan只允许resolved 500000µs / 3000000µs / 1000ms；实际值不同在preflight阶段先拒绝、零UI。bridge从同一cfg SHA再次独立计算并输出相同policy，offline validator也绑定plan和来源SHA。两个实例的stop_policy_approved必须实测为true。

默认解释精确绑定Root指定freeze008 baseline103的两份immutable源码，已在本轮重算一致：

| 文件 | SHA256 |
| --- | --- |
| `/tmp/km3-mainframework-release-artifacts/m6-c6-008/rt-builds/baseline/sources/device/src/common/config.cpp` | `74b0e49cb101eea92ba04aee082f5198c1901fa244722c94833d83a08a82618e` |
| `/tmp/km3-mainframework-release-artifacts/m6-c6-008/rt-builds/baseline/sources/device/include/km3/config.hpp` | `45c1b8e7d7ca90b4a6f501c95d1f3fe633200a1520a7efa39f118504d7f237a1` |

policy中的config_sha256是实测 `054564a1c8e6799457e0039ce7c950d4cb37dcb6f35573aaa53476dd90120503`；defaults_interpretation_source_sha256是上述immutable源码解释依据，不声称远端读取到了源码。Root仍必须独立批准当前ELF的来源；preflight只按outergate精确ELF测量，不把工作树SHA或PID冒充部署身份。

capture_public_once的函数签名、公开包返回schema和UI操作语义均未改；本修正只改变B4正向TCP控制样本的settlement验收。无新帧、无新observer invocation、无TTL扩展；公开签名≥24秒/每连接3.5秒/每send3秒、自然过期、exact replay、所有拒绝码和authority release检查保留。

本地新增有意义fixture：expected2通过；正向0/1/3拒绝；after三行未settled拒绝；负向三个计数分别增长拒绝；原3秒剩余不足则零sleep追加；默认/显式network字段来源正确、未知超时或未批准第二实例拒绝。原21项仍跑但原样历史日志未覆盖。最终输出见local-tests-015.stderr.txt及watchdog-source-delta.json；它们是假端/离线证据，不是实际watchdog验收。
