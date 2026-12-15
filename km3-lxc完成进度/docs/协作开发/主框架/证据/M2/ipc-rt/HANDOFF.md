# M2 IPC / rt-controller / CMake 检查点

时间：2026-11-06；本线程按root明确要求现在停止新增编译/测试，由fresh laborer/Sol/high/fork none继续同一授权域。不是任务完成或放弃。actual runtime input/resolved metadata不可得=unknown；M2开工前packet保守估<140K，当前结合大量可见读写保守估180K–195K（非实际token用量），因此在大规模构建前交接。

## 所有权与边界

接手本域：

- `device/src/apps/rt-controller/main.cpp`
- `device/include/km3/middleware/**`、`device/src/middleware/**`
- 内部协议 `device/proto/km3_ipc.proto`；**不改M1对外km3.proto**
- 必要SafetyMonitor接线（本线程尚未修改其源/头）及新POD/SPSC桥
- `device/tests/test_ipc*.cpp` / `test_rt_pipeline*.cpp`（**尚未编写**）
- `device/CMakeLists.txt`、必要依赖helper、自动聚合helper
- root已扩权：仅 `tools/check-drivers.sh` 的(c)反向可达，`tools/tests/test_check_drivers.py`；(a/b/d/e)必须保持原断言
- 三个软件mock CMake：两个已批准mock目录以及`device/drivers/_template/mock/CMakeLists.txt`（driver owner明确交由本域）
- 报告应最终写`docs/协作开发/主框架/M2-ipc-rt.md`，目前只有本交接文件，不能将其称为验收报告。

其他owner：

- `/root/m0_board_network`：config、DriverHost、软件mock、RS485/Modbus、new-driver.sh --mock脚手架。不要修改其正在写的源码。
- `/root/m1_security`：core/video、安全状态与command processor、network runtime；未最终freeze。
- `/root/m2_fake_clients`：`tools/testing/verify_device_framework.py`独立真core/rt/video本地集成runner，已ready；需最终二进制路径，不能擅自让他重建。
- `/root/m1_review`：M2只读复审已启动；接手owner需通知稳定文件列表。

保留所有脏树，不commit/push，不sudo/安装/解包，不远端、不发帧、不真实硬件、不遍历/读写harness。native mock明确允许。后续三方final ready后先封存源码hash，再none/ASan/TSan(setarch -R)/arm64矩阵。M1证据可直接引用，不重读大量日志。

## 本域新增/修改文件

已落代码：

1. `device/proto/km3_ipc.proto`
2. `device/include/km3/middleware/ipc.hpp`
3. `device/include/km3/middleware/rt_bridge.hpp`
4. `device/include/km3/middleware/runtime_pipeline.hpp`
5. `device/src/middleware/ipc.cpp`
6. `device/src/middleware/runtime_pipeline.cpp`
7. `device/src/apps/rt-controller/main.cpp`（主体改造，已clang-format本域文件）
8. `device/cmake/Km3DriverRegistry.cmake`
9. `device/drivers/mock_thruster/CMakeLists.txt`
10. `device/drivers/mock_climber/CMakeLists.txt`
11. `device/drivers/_template/mock/CMakeLists.txt`
12. `device/CMakeLists.txt`
13. `tools/check-drivers.sh`（只(c)增加固定已知helper路径的验证，原(a/b/d/e)未改）
14. `tools/tests/test_check_drivers.py`

新增证据：本目录`run.py`（从M1证据runner复制，逐条argv+returncode+完整log）、`registry-fixture-initial.{json,log}`、`registry-fixture-final.{json,log}`、`driver-gate.{json,log}`。M2尚未运行任何CMake/g++构建，也没有M2进程/二进制在后台运行。原/tmp M0/M1构建保留，不能误当作M2产物。

## 三方冻结协议

### IPC

外部包名`km3.protocol`；内部新包`km3.ipc`，导入冻结的`km3.proto`。

- `Request{request_id=1, Channel channel=2, oneof{Message message=3, ControlIntent intent=4, bool query_state=5}, uint64 deadline_mono_us=6}`。
- `Channel DIRECT=0 / RELAY=1`。
- `ControlIntent{channel,active,now_mono_us}`：只有安全链通过的真实控制意图可active；网络连接/5s heartbeat不可续租；相同channel的inactive/status确认不延长watchdog。通道变化需即时reset。
- deadline由core精确从签名墙钟ts+timeout剩余预算投影到同机MonotonicUs，processor的Admission已提供`deadline_mono_us`；boundary严禁重置timeout，0/已过期/超过receipt+timeout拒绝。owner已确认赋字段。
- `Reply{request_id, Message message}`；ACK/RESULT可靠经ROUTER/DEALER，保留完整标准Message封装。
- `State{Message message,driver_submit_count,stop_request_count,sequence,repeated StopOutcome stop_outcomes,stop_unknown_count,safety_event_seq}`，PUB/SUB为**单part裸State**。query_state通过可靠Reply返回STATUS_REPORT。
- `StopOutcome{instance_id,runtime_id,execution_state,completion_basis,error_code,event_seq}`：持续每实例最新停止终态；watchdog无外部command_id，不能伪造命令RESULT。core已知保留mode=stop_unknown；后续应严审这个持续快照是否足够满足安全事件不丢要求。
- `IpcClient(const std::string& command_endpoint,const std::string& state_endpoint)`；`Status Send(const ipc::Request&)`；`bool Poll(ipc::Reply&,int timeout_ms=0)`；`bool PollState(ipc::State&,int timeout_ms=0)`。同一个core io线程构造/使用/析构。
- `RtIpcServer`同owner线程，Receive获取routing_id、SendReply、Publish。C API ZMQ；LINGER0/MAXMSGSIZE1MiB/HWM1024；ROUTER mandatory+UID filter；bind后chmod两个socket0600。没有将任何socket/proto对象放RT。
- 私有端点来自`cfg.ipc.command_endpoint/state_endpoint/video_endpoint`，全部ipc://绝对规范路径，config owner校验互异；endpoint父目录须已存在。当前IPC `IsPrivateIpcEndpoint`只作基本绝对路径/无..检查，强校验在config。

### Host / 注册

`driver_host.hpp`已由owner落地，可读取但不要改：

- namespace`km3::driver`；`DriverHost::Start(const DeviceConfig&,DriverModelRegistry,BootId,HostTransportFactory*=nullptr)`；`Tick(uint64_t)`；`Close()`；M1 IDriver Submit/RequestStop/ReadSnapshot/PollResult，**全部由同一boundary线程调用**。
- `Capabilities()`返回DriverCapability向量，字段含instance_id/runtime_id/model/kind/source/operations/limits/completion_basis/available/stop_policy_approved。
- `Stats()`字段submit_calls/accepted/dispatched/stop_requests/endpoint_open_count/cancelled/can_received。pipeline另有实际逐Host调用counter，绝不把意图计成调用。
- 默认transport_factory=nullptr，只有软件mock可运行，不打开真实端点；软件mock绑定mock_buses；每物理端点唯一owner/串行事务由Host负责。
- `DriverModelRegistration{StaticDriverRegistration factory,bool software_only,const char* kind,const Operation* operations,size_t operation_count, can_filters callback,receive_can callback}`。
- `DriverModelRegistry{const DriverModelRegistration* entries,size_t count}`；`BuiltinDriverRegistry()`由本域CMake生成，Host没有中央型号白名单。
- 每目录`registration.json{model,header,symbol,software_only:true}`：header为**本目录driver/下basename.hpp**，symbol返回DriverModelRegistration值的无参namespace限定函数。两已批准mock的symbol分别`km3::drivers::mock_thruster::Registration` / `mock_climber::Registration`；owner已补true。
- helper单入口`include(cmake/Km3DriverRegistry.cmake)` + `km3_register_mock_drivers()`；只在drivers第一层枚举目录，拒绝symlink/protected目录，不遍历harness。读取model自己的descriptor，校验model/header/symbol/boolean/realpath，然后软件descriptor才add_subdirectory。生成显式local static array，在boundary首次调用初始化，没有全局构造器或dlopen。
- PMP仍原字面量挂点，生产library EXCLUDE_FROM_ALL+禁止旁路，测试私有宏保留；不能为聚合改动其OD/守卫/断言。

### 配置

config owner已落`DeviceConfig.schema_version=2`字段组，旧schema1仅兼容原CLI校验/开发循环；完整core/rt framework必须schema2且ValidateRuntimeConfig通过。

`runtime{rt_priority=90,rt_cpus={4..7},boundary_cpus={0..3},require_realtime=true}`；宿主fixture显式取os.sched_getaffinity可用CPU并require_realtime=false，不降低生产默认要求。其它字段listen_address/listen_port、authorized_users_file/device_key_file/replay_state_file、ipc三端点、mock_buses/instances、driver_queue_capacity/driver_max_pending等由config owner负责。

## 实现形状与尚未验证点

### RT bridge

`RtBridge`持固定RtWork/RtDecision SPSC64、DriverSnapshot SPSC256、固定snapshot数组；boundary唯一输入producer/结果consumer，RT唯一Step consumer/decision producer，无多producer。intent/stop是lock-free原子mailbox，不占普通queue。Step仅POD、SafetyMonitor、有限循环，无protobuf/JSON/ZMQ/IO/分配/等待锁。

普通RT审批用DriverCommand/CommandLimits/deadline，需feedback的命令要求fresh有效snapshot。输出满则不consume输入，不能丢审批结果。P1 owner先RequestStop，桥仅额外latch和epoch使旧审批失效。Watchdog只在真实合法意图后arm，500ms/3s切换，epoch供boundary全实例stop。

独立ESTOP当前设计进程内永久latch，后续普通动作拒绝（fixture ESTOP放最后或restart RT）；watchdog停止可由新合法意图恢复，stop_unknown会使所有capability unavailable防止未确认停止后继续动作。此语义已发core/fake owner。

### Boundary pipeline

普通请求最多64，待RT审批后Host::Submit，成功才ACK accepted；Host terminal变RESULT，ACK在RESULT前保留；terminal回复背压时保留、不挤占stop map。每轮接收仍运行，P1先直接Host::RequestStop全approved实例，不依赖RT或普通结果queue。Watchdog stop同样逐实例计数，Host terminal更新持续StopOutcome；snapshot target/measured仅按DriverSnapshot有效位上报，不伪造实测。

**已知需严审/补齐**：

- 还没有任何M2编译；代码仅静态实现，不能写“已通过”。先最小编译消除编译/链接问题，再按owners freeze合并测试。
- `RuntimePipeline::Shutdown`现在只一次StopAll/Tick/Events/Replies/Close，Close busy只打印unknown后析构；需要进一步保证有限shutdown预算、终态排空/显式unknown与未送达回复保留，不可假称完整可靠收尾。
- stop map上限256时当前先执行StopAll后返回ACK rejected EDeviceBusy（已执行安全停止但响应容量不足）；需要review/修正这个极端响应语义，不能让普通队列满阻断真实stop。普通饱和路径已有独立storage，但**尚无测试**。
- pub状态仅保存每实例最新StopOutcome及累计unknown/event_seq，不是完整无限事件日志；要求“事件不丢”应由接手者进一步验证/补可靠安全事件消费策略，不能凭目前代码宣称满足。
- 无效普通请求/查询的即时拒绝若ROUTER背压，当前会在transport timeout体现，未保留rejection队列；accepted ACK/RESULT有持久pending map。判断是否需进一步强化。
- RuntimePipeline.Tick运行异常目前没有boundary runtime catch（启动constructor有catch）；需审查异常停机安全处理。
- State capabilities的ranges当前为每目标同时列output_percent/speed_mps，虽supported_commands受真实operation约束，仍应改为仅与本目标operation对应的range，避免非必要的能力暗示。
- RtBridge只接watchdog与command limits/feedback freshness，没有接MotionController任何占位厂家帧；不要引入它。传感器/全局位置裁决尚未完整联调，不能把本桥当作物理安全认证。
- RT main已在任何解析/分配前降SCHED_OTHER；boundary先降策略+严格验证affinity再分配Host/ZMQ；RT所有string/timer初始化移到ConfigureRealtimeThread前。成功提FIFO后只有固定记录/原子/SPSC/周期Step；退出先降OTHER失败则_Exit，再日志/join。需要**覆盖从调度切换成功开始的整个区间**的allocation/IO注入测试，而非仅Step的new计数。
- 主线程exact affinity(schema2)必须严格验证，不能为宿主静默忽略；fake fixture可用CPU由runner显式注入。原schema1 CLI / --validate-config-only / SYNC默认关闭行为必须保持。

## CMake现有挂点与下一条最小命令

已改：

- km3_hal加入owner新`src/hal/serial_rs485_device.cpp` / `modbus_codec.cpp`。
- `km3_driver_host`=owner `src/drivers/driver_host.cpp`+generated registry，links API/HAL/config及自动聚合mock targets。
- `km3_ipc_proto`生成新内部协议；`km3_ipc`=ipc.cpp，links内部proto/common/ZMQ。
- `km3_rt_pipeline`=runtime_pipeline.cpp，links IPC/Host/rt_control（后者原库没有反向依赖security）。rt executable链接pipeline，不把security传入RT原语库。
- `km3_command_security`=core owner security_state/command_processor/protocol_adapter；`km3_device_core_runtime`=runtime.cpp，links command security+IPC+Boost header-only+SSL/Crypto；`km3_video_catalog`=catalog.cpp，links command security+IPC；core/video executable links对应目标。需与owner确认新增最终源清单。
- **还未挂接任何M2新CTest**（test_core_security/driver-host/serial/IPC/RT instrumentation等owner测试也待加入）；原20定义仍保留，尚未在M2构建验证。

推荐下一步先联系owner确认当前源码ready和准确tests列表；可先做不涉及Host/core实现的最小目标编译：

```sh
cmake -S device -B /tmp/km3-mainframework-m2-host -DCMAKE_BUILD_TYPE=Debug -DKM3_SANITIZER=none -DCMAKE_EXPORT_COMPILE_COMMANDS=ON
cmake --build /tmp/km3-mainframework-m2-host --target km3_ipc -j2
```

这些**尚未执行**。配置也会验证descriptor/所有源存在；若owner还在写源，先协商再判失败。之后再编`km3_rt_pipeline` / `km3-rt-controller`，补关键测试与主机IPC实进程、普通队列满P1、watchdog reset/unknown/全实例stop，再freeze一次跑矩阵及fake clients。任何新源码修复应由对应owner执行，不覆盖其编辑。

## 已跑数量与失败原文

- `registry-fixture-initial`: 2测试，其中index7负例失败，真实rc1。原因是fixture用`forbidden_driver`不属于原(a)只识别km3前缀的范围，**未改原(a)**；fixture改为`km3_forbidden_driver`。
- `registry-fixture-final`: 2/2 rc0，内有8个负例子场景：缺include、缺调用、缺descriptor、model不匹配、header越界、helper无实际add、缺五件套、原链接白名单拒绝。
- `driver-gate`: 3模型（PMP+两个软件mock），五条断言rc0。
- 三个上述命令的argv/returncode/完整log在本目录。最早有一次shell同时跑unit和gate，unit失败被末尾gate rc0遮住；随后已用独立runner真实保存失败rc1与修复后rc0，未据合并shell声称通过。
- 没跑M2 C++编译/CTest/ASan/TSan/cross/fake clients，**所有这些待接手完成**。没有M2后台构建/测试/服务进程。未运行/开启真实硬件或SYNC。

M1终局证据与源码freeze在`证据/M1/build/`，报告`M1-build.md`：当时device20×3、server2×3、Android17（root独立）、tools51、cross/四闸门通过，OD既存rc1。那些结果不适用于当前M2新源码。

## 检查点写完后的owner更新

`m0_board_network`刚通知其M2源码freeze：driverhost/config/serial/sharedcodec/mock dirs/new-driver.sh --mock稳定；owner独立结果config31tests196checks、host9tests293checks、PTY8tests65checks、原HAL102checks全rc0，scaffold五件套+生成源码Werror编译+两闸门rc0。这些是owner报告，接手者仍需自己的集成构建/测试。其旧硬件_template仍旧CANopen API，root将fresh子任务补M1 fail-closed适配；本域不得擅自修改旧template/OD。
