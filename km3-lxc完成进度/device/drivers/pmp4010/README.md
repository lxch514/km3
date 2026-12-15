# pmp4010 — PMMP4010B 机身抬降电机 A

M13 当前对象为 **1 台 PMMP4010B、节点 1、模块-2、经典 CAN 1 Mbit/s**。节点与传输由调用方配置；C++ 接受 `ICanDevice` 的 SocketCAN 或 USB 经典 CAN 后端，厂商 SDK 由 HAL 实现。历史四节点接口保留，`DriverConfig::node_count=1` 支持本次现场形态。

用户 2026-11-11 明确批准仅移除此型号的 OD 全局编译和发帧阻断。`od.json` 原样保留：**97 条 entries = 90 verified + 5 unverified + 2 assumed**；`od::kOdVerified=false` 仅报告事实，不再阻止已实现的协议路径。未核对项仍为不可寻址哨兵，verified 引用规则不变；模板和其它型号的默认毒化策略未改。

`driver/pmp4010_linear.hpp` / `.cpp` 提供独立非实时轴线程使用的 `LinearSession`。实读四个 608F/6091 参数，结合有效的 `mm/电机轴转` 换算 PP 目标、速度、会话软件零点。默认 4 mm/电机轴转来自用户 2026-10-19，**未实测校准**；131072 U/转只作为离线金标，不替代设备读值。没有 Python 协议或换算副本。

`Review` 只读并生成一次性审阅令牌；`Execute` 重新核验静止、607C=0、标定、限位、配置行程和速度/加减速度上限，然后触发 PP，立即返回，不等待到位。界面须先启用，再分别审阅/执行。点动使用相对 `Review(step_mm,true,speed_mm_s)`；停止、失能、故障复位和设软件零点是分开的 API。失败发送锁存、超时隔离均无自动重试或自动恢复。

同一实例只允许非实时 owner 串行调用；共享物理总线的多个节点由运行时单 owner 顺序调度，不得并发争抢 SDO 接收队列。界面通过运行时请求和快照与该线程交互；本层不启动线程、不等待其它轴、不做 NMT。普通运动与机械设零不保存参数；独立、显式的节点改号事务会提交一次保存全部参数命令，见下文。机械零位仅允许 method35 当前点，成功不代表掉电保留。每个 SDO 有配置预算；多 SDO 操作总时间是这些有限预算之和。SDK 自身无 deadline 的风险由 HAL/运行时交付报告另外说明。

`registration.json` 声明 `kind:lift`、`SetLiftPositionMm` + `StopLift`、`runtime_enabled:false`。工厂明确拒绝生产创建，USB 生产管线接线另立任务。M11 `lift_options` 的范围、方向、容差可转入会话配置；`reduction_ratio` 只校验并保留元数据，不重复乘入实读电子齿轮和已定义为电机轴每转的 mm 参数。未来生产工厂须另行冻结机械映射语义。

本轮 focused host/mock 验证不代表硬件、抱闸、带载、标定或失联停机验收。详细线程与安全边界见 [CONTRACT.md](CONTRACT.md)，资料与反馈能力唯一声明见 [硬件索引](../../../docs/硬件手册/PMP4010/README.md)。

## 既有维护工具

`tools/pmp4010.py` 是独立 Python 维护入口，使用共享 `tools/hwtui`、生成常量和同版 OD；`tools/pmp4010_simple.py` 是既有手动界面。它们的 Python 协议实现和独立守卫保持原样；本次 C++ OD 例外没有移除这些守卫。新的 C++ 直线会话使用 C++ 标准协议层，不调用这些 Python 协议文件。维护工具和 C++ 台架的能力与运行条件应分别查看对应帮助及契约。

```sh
python3 device/drivers/pmp4010/tools/pmp4010.py --help
python3 device/drivers/pmp4010/tools/pmp4010.py --test
python3 device/drivers/pmp4010/tools/pmp4010.py --od-dump
python3 device/drivers/pmp4010/tools/pmp4010_simple.py --help
```

`--test` 为离线 MockBus 检查，`--od-dump` 只读取本地元数据；`--scan` 则发送 SDO 上传请求，并非被动监听。RT 服务 active 时，发帧操作还需工具自己的显式确认；维护工具的运动及参数守卫另行生效。接口配置、启停和维护包部署不由驱动自动执行。原始计数、SDO、PDO/SYNC 传输和错误边界见 [驱动契约](CONTRACT.md)，协议出处见 [E06 手册](../../../docs/硬件手册/PMP4010/协议/一体化低压伺服电机CANopen通信用户手册-E06.md)。

```sh
cmake -S device/drivers/pmp4010/tests -B /tmp/pmp4010-m13 -DKM3_SANITIZER=none
cmake --build /tmp/pmp4010-m13 -j2
ctest --test-dir /tmp/pmp4010-m13 --output-on-failure
python3 tools/hwdriver/gen-od.py --model pmp4010 --check
```

`SetRange(min_mm,max_mm)` 更新当前会话软件范围，须双采样静止且新范围包含当前位置；它会撤销旧审阅，不写 607D 或其它 OD。`Config()` 返回有效比例和范围，界面应在配置成功后读回显示。

每次运动按量化后的三角/梯形轮廓估时，预算为预计秒数×倍率（默认2）向上取整到毫秒，再加余量（默认2000 ms）；超过最大预算（默认600000 ms，10分钟）会拒绝启动。三个字段可由 `LinearConfig` 配置，均不是厂家额定值。到期先检查真实到位条件，未到位则锁存超时并只尝试一次快停；隔离时零新帧，快停失败单独保留，不自动失能或重试。仅明确 Stop/Enable 成功并完成真实状态读取后解除锁存。仍需调用方持续 Poll；离线测试不证明现场到位或停止。

机械零掉电保留待现场验证：E06 §6.7.4.1 只明确 method35 把当前位置作为机械原点；§7.6 位置恢复模式 2005:18 与 §7.8 编码器电池可能影响断电恢复。当前不写 2005:18、不保存1010、不发NMT/reset。请由现场操作者在受控条件下记录回零前/后、真实掉电重上电后的原始位置与物理参考；不得把 mock 的零读回作为持久化证据。

机械零的新周期只由 bit12 的低→高证明，bit10 到位变化不能代替。启动前 bit12 低时允许首次轮询直接完成；启动前已高时须在本次启动后观察低→高，再满足原有到位及零读回/失能/PP 恢复条件。若固件完成过快而无法观察低电平，将在原预算内返回超时、结果未知；命令可能已执行，不得自动重试，详见契约。

M28：`zero_stationary_tolerance_mm` 默认0，普通生产调用仍使用严格计数门槛。独立台架显式设为0.001mm，并同时受 `position_tolerance_mm/10` 上限约束；只用于 method35 两次静止准入，保留新鲜双样本、两次原始速度0及校准相同要求。Enable、清错、比例、范围、会话零点的原严格门槛不变。实际设零结果仍要求新回零周期、6064精确0和失能PP恢复。

M28物理轨迹：`acceleration_mm_s2/deceleration_mm_s2` 同为0时保留原10000原始单位配置。独立台架默认各50mm/s²（25mm/s的名义加减速各0.5秒），在实际 Execute 才写6086=0并回读，显式采用E06梯形轨迹；6083/6084按本次实时608F/6091换算为最近整数，半单位向上，量化为0或超uint32拒绝。Review冻结量化值，按量化值估时，并在Review/Execute核对60C5/60C6；修改profile撤销旧审阅，不改在途运动。SetProfile仅改主机设置，无SDO。实际加速时间、机械位移精度仍需现场验收。

显式 Stop 仍发6040=2。E06 §4.1.4表4-6规定605A=0自由停，1取6084，2取6085。本轮不写605A/6085；Review读取两者供日志解释，周期Poll不增加这两次读取。不能把正常PP终点减速设置当作所有Stop的0.5秒保证。605A由既有verified聚合条目下的只读子对象开放，通用写入仍拒绝。

`ConfigureNodeId` 是独立不可自动重试的事务：要求失能、严格静止、1000的402身份、200C:02与当前配置地址一致、1010支持值1；只接受与当前不同的1..127。调用方必须确认现场只连接这台电机并排除已知工作集冲突。先在旧地址单次写200C:02并读回，再单次写1010:01=0x65766173保存全部参数。ACK、RAM读回、保存ACK和保存对象原始读值分别记录；1010读回1可能表示能力，不作为持久完成或重上电验收证据。任一可能发出的ID写入后，会话冻结Enable、运动、清错及配置，仅观察、Stop、Disable与资源释放保留。旧地址不自动切换；由人关闭会话、单独重上电并重新发现。掉电保留未测。
