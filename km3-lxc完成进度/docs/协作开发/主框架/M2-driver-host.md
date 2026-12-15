# M2 驱动 / 配置 / RS485 子域交付与交接

日期：2026-11-06。源码已冻结待统一集成；本子域完成软件mock与PTY直接验证，未打开物理CAN/串口、未远端部署。**旧硬件模板迁移尚未完成**，准确遗留路径见末节，不能把本报告解释为整个M2已完成。

## 公共签名与配置冻结

头文件 `device/include/km3/driver_host.hpp`，命名空间`km3::driver`。DriverHost实现M1四入口，另提供：

```cpp
Status Start(const DeviceConfig&, DriverModelRegistry, BootId,
             HostTransportFactory* transport_factory = nullptr);
void Tick(uint64_t now_mono_us);
Status Close();
const std::vector<DriverCapability>& Capabilities() const;
HostStats Stats() const;
Result<InstanceId> FindInstance(const std::string& runtime_id) const;
```

全部由唯一非RT boundary线程串行调用。RT只通过预分配POD边界参与安全审批，不调用host、HAL或工厂。`DriverFactoryContext`包含已校验实例、boot、借用CAN/串口指针与owner单调时钟指针；实例工厂不能另开同一端点。注册元数据包含M1 factory、software_only、kind、Operation列表和可选CAN过滤/接收回调，型号不依赖proto/网络。

`registration.json`格式为`{model,header,symbol,software_only:true}`；symbol返回DriverModelRegistration值。CMake owner自动扫描描述生成BuiltinDriverRegistry，只有显式software_only=true目录进入本轮运行注册。两个参考型号只软件模拟、不打开HAL：mock_thruster支持SetThrusterPercent，mock_climber支持Climb/StopClimb。CMake文件由独立owner维护，本子域没有写CMake。

与core/IPC owner联合冻结的字段：

| JSON | C++ DeviceConfig | 约束 |
| --- | --- | --- |
| schema_version | schema_version | 旧省略=1；新core运行要求2 |
| network.listen_address/listen_port | 同名 | 显式IPv4与非零端口，不用deprecated g30_ip |
| network.server_url/server_ca_file | 同名 | server_url空禁C，非空wss；空CA由core使用系统CA |
| network.heartbeat_interval_ms/heartbeat_timeout_ms/status_interval_ms | 同名 | 缺省5000/30000/1000；timeout>interval，status为1Hz |
| network.iface_g30/iface_uplink | 同名 | 显式不同接口；宿主可lo和未使用uplink metadata |
| network.sync_enabled | rt.sync_enabled | 缺省false；当前mock-only运行拒绝true |
| security.authorized_users_file/device_key_file/replay_state_file | 同名 | 显式规范绝对路径，replay位于storage.data_root子路径 |
| ipc.command_endpoint/state_endpoint/video_endpoint | ipc对应字段 | 不同ipc://规范绝对路径；socket目录权限由运行owner建立验证 |
| runtime.rt_priority/rt_cpus/boundary_cpus/require_realtime | runtime对应字段 | 配置提供；CPU不可重复或交叉，合法优先级；实际affinity/FIFO由boundary owner验证 |
| drivers.queue_capacity/max_pending | driver_queue_capacity/driver_max_pending | 普通队列≤128，票据记录≤256，max_pending≥queue_capacity |
| bus.mock[] | mock_buses | logical/device=software:.../protocol=software |
| instances[] | vector<km3::DriverInstance> | instance_id/runtime_id/inventory_id/model/bus/address/limits/stop_policy_approved/max_age_ms/completion_basis |

实例limits必须显式包含finite max_percent(0..100)与非负finite max_climb_speed_mps；不沿用RtParams默认值作型号安全限值。runtime id最大23字节，ID/名称/地址冲突、未知型号、非法能力/量程或端点别名冲突在打开HAL前拒绝。物理路径经规范化/软链接解析检查别名，串口格式与参数一端点一份。串口参数来自BusEndpoint.serial，baudrate与外层一致。

LoadConfigText保留旧schema1解析与原测试；ValidateConfig继续兼容维护/迁移用途。新core必须调用ValidateRuntimeConfig，要求schema2及监听/IPC/安全字段、强制时间同步策略。旧g30_ip/g30_port仅deprecated解析，core不能使用。设备key文件实际缺失时由core禁用C并诊断，不阻断A；本配置器不读取私钥。模板移除g30_ip，网络/安全/IPC故意留空，应被运行校验拒绝；实例全绑定软件端点。原物理端点清单保留，不绑定就不打开；ttyS5映射只登记，未擅改。M5只能patch实板既有配置，不能整份覆盖模板。

## 受理、结果和停止

普通命令受理先预留固定票据记录，保留Accepted、Sent与终态状态；有界队列满或记录未交付完时明确EDeviceBusy。票据在同一host对象重启后仍不复用。Tick每轮至多派发一条普通命令；型号事件被映射回host全局ticket，检查instance/boot与确认依据。未发送截止为Failed，已交给型号且可能执行的截止为Unknown；write_ack不填充实测反馈。每个受理ticket的终态存于其固定记录，只有PollResult交付后才释放，不因普通队列/结果积压被覆盖。

每实例单独预留停止槽。RequestStop先锁存并调用已批准停止挂点，再把尚未派发的普通票据标为Failed/ECommandRejected，不等待取消结果成功入队。普通资源满不影响停止槽；同pending停止返回同ticket，core负责多command_id扇出、每条请求仍独立验签/防重放。已派发动作不伪称未执行。停止确认预算已过仍执行已批准策略，但不能报告过期Confirmed；无确认则Unknown/ECommandTimeout。停止锁存后禁止新普通动作，不因重连恢复动作；当前无自动解锁入口。

没有已批准策略则ECommandRejected，不给吸盘猜测断电/泄压。软件型号的普通与停止事件槽也分开，即使普通结果未读也可锁存stop。本实现不抢占进行中的物理事务、不证明实际停止时延。Close对未交付票据生成真实失败/未知，返回EDeviceBusy要求调用者排空PollResult后再Close，避免主动擦除终态；析构不隐式发停止/运动指令。

## 端点owner与RS485边界

只为有实例绑定的端点建立owner；同端点共享一个HAL。生产默认factory=nullptr，两个软件型号必须绑定software端点，根本不调用物理factory。可显式注入HAL工厂；本测试只注入MockCanDevice，验证两实例共一个Open、过滤并集、owner唯一Receive后按实例规则分发，发送记录为空。没有把旧MotionController占位帧接入。

SerialRs485Device使用termios、O_NONBLOCK、排他tty、内核RS485方向控制；不支持所需方向/发送完成证据的设备明确失败，不猜GPIO。真实模式的发送完成证明为TIOCOUTQ队列为空及TIOCSERGETLSR/TEMT，避免调用可能无期限阻塞的tcdrain；方向稳定延迟与所有收发等待包含在同一个绝对单调期限内。PTY模式只接受解析到/dev/pts/数字的路径，用于测试，不触及物理串口。

Modbus共享codec负责CRC、站号/功能码、长度、范围与写ACK回显核验；MockRs485Device复用请求编码。ModbusWrite只有正确CRC/地址/功能/寄存器/数据或计数回显才成功；异常应答明确拒绝，不能当ACK。WriteOnly仅证明传输完成，不代表执行确认。

Modbus无事务ID。超时、CRC错、地址/长度失配或不可信残留后永久poison该对象；后续请求不发送并ECommandRejected，Close/Open也不能清除。不存在自动重发/flush后盲信。恢复边界是现场外部确认对端重启或输入/协议状态确已清空后，由上层显式新建对象；单纯重新打开串口不足以证明迟到应答消失。有效Modbus异常应答属于有边界的明确失败，可以继续后续事务。真实收发、GPIO/方向时序和实际停止全部未验收。

## 脚手架与剩余模板项

`new-driver.sh --mock`新增独立软件模式，默认dry-run，只生成本型号五件套和registration.json，不写中央CMake/canopen_nodes.json/硬件手册；任何已存在目录均拒绝覆盖。原硬件CANopen CLI、节点分配与手册流程完整保留，不调用旧模式更新现场映射。软件子模板为`device/drivers/_template/mock/`，新API只软件状态、空OD条目，既不伪造厂家手册也不改verified状态。checker按现有规则检查五件套与引用；自动聚合可达检查由CMake owner负责增强。

**未完成且必须交fresh任务：旧硬件模板** `device/drivers/_template/driver/<代号>_driver.hpp`、`<代号>_driver.cpp`、`tests/test_<代号>.cpp`、相关CONTRACT/README仍是旧CANopen接口，尚无M1 IDriver的failclosed适配。后续须保留未核OD的#error与旧测试断言，补Submit/ReadSnapshot/PollResult/RequestStop合同；不得把软件子模板完成等同于整个硬件模板迁移完成。模板CMake仍由构建owner维护。

## 直接验证、失败与清理

限定子域直接g++ C++17 `-Wall -Wextra -Wpedantic -Werror -pthread`：

| 验证 | 结果 |
| --- | --- |
| 配置 | 原26例/161断言 → 31例/196断言，rc0 |
| DriverHost | 9例/293断言，rc0；含100个唯一票据与终态、队列满stop、Unknown、单HAL/RX过滤 |
| RS485 PTY | 8例/65断言，rc0；分段/异常/CRC/地址/超时迟到/错误ACK/未确认写 |
| 原HAL回归 | 102断言，0失败，rc0 |
| 新软件脚手架 | dryrun不写/apply五件套/拒覆盖/中央hash不变/无手册写入/生成源编译，全部断言通过 |
| 驱动闸门、手册闸门 | 各独立rc0 |

原始命令、完整输出与rc见[证据目录](证据/M2/drivers/)，其中verify-*.log保留全部版本。首次host/codec构建有两条misleading-indentation的Werror，已修正后重跑，失败日志保留；没有只保留最后成功。scaffold再次apply的rc1是预期拒覆盖测试，记录expected=1。本报告没有把直接编译替代统一none/ASan/TSan/arm64构建，也没有宣称真实串口/真机通过。

所有PTY fd/线程按测试生命周期关闭，没有本地后台进程。/tmp/km3-m2-*直接编译及脚手架fixture刻意保留供集成复核。未sudo、未远端、未真实发帧、未commit/push、未读取/遍历/修改harness。修改范围与SHA256见source-freeze.json，后续集成如改源须更新冻结与复测。
