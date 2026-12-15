# L7P 爬绳器驱动

归属逻辑总线 `RS485-1`（与继电器共线，参数须整组一致）；框架模型键 `l7p`；协议 Modbus RTU，站号 `0x02`、`9600` `8N1`（站号与串口参数都来自配置，不写死在代码里）。

本驱动取代原离线实现：仍是同一套 `IDriver` 四入口，补上真实的整机工厂入口、型号参数文件与实机台架。`ClimbDriver` 是唯一实现，离线单测、台架与整机走同一份代码。

## 目录

| 路径 | 内容 |
| --- | --- |
| [driver/l7p_driver.hpp](driver/l7p_driver.hpp) | `ClimbDriver`：命令票据、预检、使能/抱闸、调速、停止序列、快照 |
| [driver/l7p_config.hpp](driver/l7p_config.hpp) | 型号参数结构与 `key = value` 解析/校验 |
| [driver/l7p_registers.hpp](driver/l7p_registers.hpp) | 寄存器与位定义，逐行带手册页码引用 |
| [driver/od.json](driver/od.json) | 事实台账：verified 只证明所引手册页 |
| [driver/l7p.conf.example](driver/l7p.conf.example) | 型号参数样例，**每个值都要现场核定** |
| [CONTRACT.md](CONTRACT.md) | 行为契约、票据与时间边界、RT 可达性 |
| [tools/README.md](tools/README.md) | 单模块台架参数与判据 |
| [tests/README.md](tests/README.md) | 离线 PTY 回归范围 |

资料与反馈能力（`readback`）的唯一声明在 [硬件手册索引](../../../docs/硬件手册/L7P/README.md)；寄存器来源见 [寄存器与状态](../../../docs/硬件手册/L7P/协议/寄存器与状态.md)。

## 支持子集

- 纯速度模式：`P00.01=1`、`P03.00=1`、`P03.01=0`（方向由 `P03.04` 的符号决定）。
- 唯一一台常开（功能码 3）SRV-ON，且该 DI 的物理电平为低；任何 INTSPD 选择功能（14/15/16/49）都不得分配。
- `DO3=BRK-OFF`，`P05.06<=2`（断使能后收在动态制动状态）。
- 预检全部只读：任何一条不满足就拒绝动作，**不写参数、不清报警、不复位**。

## 正转 / 反转 / 调速

- 命令入口是 `Climb`：`value` 是米每秒（非负），`direction` 是 `Up`/`Down`。实体方向由型号参数 `up_sign` 显式给出，代码不假设 `Up` 就是电机正转。
- 速度换算：`rpm = round(value × 60 ÷ metres_per_motor_revolution)`，再按 `up_sign` 与方向取符号；`|rpm|` 不得超过 `max_rpm`；非零但不足 1 rpm 的请求按非法拒绝，不静默夹紧。
- **运行中同向调速**：驱动直接改写 `P03.04` 并回读确认，不重新使能、不重新等抱闸、不写零。实际加减速由驱动器自己的 `P03.12`/`P03.13` 决定（台架「只读巡检」可直读查看）。
- **同向连发**：伺服只有一个目标速度，所以队列里**尚未开工**的同向命令会被新命令替换（逐票 `Failed/ECommandRejected`），已发出的那条按原票据结算、不重写。这样连按加速不会积压出一串会晚到的旧目标。
- **运行中换向**：拒绝（`ECommandRejected`），必须先走停止通道并取得停止反馈。换向会让绳上载荷反向冲击，不在本驱动内放开。

## 启动与抱闸

使能顺序是：`P03.04=0` → 读回 `P00.26` 只置 SRV-ON 位（保留其它虚拟输入） → 等 `P04.38` + `brake_release_margin_us` → **要求 `RDY` + 有效 SRV-ON + `DO3` 已释放** → 才写非零目标。

最后那条 `DO3` 判据是必需的：L7P 没有"合闸"寄存器，抱闸靠 `P04.12=3`（DO3 配成 `BRK-OFF` 释放信号）经外部继电器驱动，所以"使能"到"抱闸真的打开"之间还有继电器和机械延迟。少判这一条就会在抱闸还抱着的时候下转速——表现为电机拖着抱闸转、发出尖叫声、低速反转时堵转报警。DO3 一直不释放就一直等到票据超时，报 `执行未确认`，绝不写非零转速。

反过来，停止时 `DO3=0` 是断使能后的自然结果：清 SRV-ON → 驱动器撤 DO3 → 继电器失电 → 抱闸线圈失电 → 弹簧咬合。掉电、掉线、报警都走这条路，所以是失效安全设计。

## 停止

`StopClimb` / `RequestStop` 走专用通道，优先级高于排队中的普通命令：

1. `P03.04=0` → 2. 实测转速降到 `stopped_tolerance_rpm` 以内 → 3. 核对 SRV-ON 的 DI 功能码仍是 3 → 4. 核对 `DO3=BRK-OFF` → 5. 核对物理该 DI 为低 → 6. 读回虚拟输入掩码 → 7. 只清 SRV-ON 位 → 8. 新样本确认「低速 + `RUN=0` + `DO3=0` + 有效 SRV-ON 无效」。

判据全部满足才 `Confirmed`。写 `0` 或 `FC06` 回显本身不算停止完成；确认不了就是 `Unknown`，不当成"已安全停止"。`DO3` 只是输出寄存器状态，不证明机械抱闸已咬住。

**超时兜底**：如果第 2 步的速度一直降不下来（编码器读不回、读失败、负载拖住），**不会一直等到票据预算用光**——减速窗口取 `min(2 s, 票据预算 − 200 ms 收尾预留)`，且不少于一帧读速度的 40 ms，到点就跳过 3~6 步、直接补一次"只清 SRV-ON 位"的写入，再报 `Unknown`。整机给停止的预算只有 500 ms，窗口因此约 300 ms，撤使能一定落在票据到期之前。撤使能优先于把速度证清楚：宁可报未确认，也不能把伺服留在使能态、抱闸留在打开状态。这条与简易机 `climber.cpp` 里写下的原则一致（实际速度 READ 不能阻塞 SRV-OFF）。

**停止路径的轮询间隔是固定的 20 ms**（与简易机 `stop_poll_period` 一致），减速检测和"连续两个样本"之间的间隔都按它走，不跟型号参数里的 `poll_interval_us` 走——`poll_interval_us` 只决定空闲待命快照刷新的快慢。因此把空闲刷新从 100 ms 放慢，不会连带把停车确认拖慢。

**一轮 Tick 只放一帧**：`PollResult` 是唯一推进串口的地方（v3 边界的 `Tick` 不许做 I/O），而 host 一轮 `Tick` 会连问很多次 `PollResult`。驱动用 `Tick` 补帧额、`PollResult` 扣额，把每轮上限压在**一帧**，与队列容量无关；不调 `Tick` 的台架与单测按原口径不限速。正常停车因此稳定在 15 帧（≈250 ms），台架断言上界 20 帧（≈334 ms）。单帧仍会阻塞边界线程一次读超时（默认 100 ms），彻底解法是串口独立工作线程，属框架侧（见 [CONTRACT.md](CONTRACT.md) 的"时序与阻塞预算"）。

## 通信异常

- **写结果不明**（使能位写失败，或停止途中有写失败）：驱动锁存一条"清 SRV-ON"的意图，空闲周期先读 `P00.26`、再只清 SRV-ON 位；写成功才解锁，最多试 8 个周期。锁存期间普通命令一律 `EDeviceBusy`。这是唯一允许的"补写"，不重写目标转速、不重发参数。
- **采样失败不等于已停**：传输错只把快照置 `Missing`，不改写"已确认在转"的记忆；运行状态只由新的有效样本重新判定。
- **HAL poison 之后驱动无能为力**：`modbus_rtu.hpp` 对 timeout/CRC/地址/长度错误把会话永久 poison、没有复位入口，驱动连补写都会被拒。此时只剩现场硬件安全链和断电伺服，软件只报 `Unknown`；恢复通道属框架侧（见 [CONTRACT.md](CONTRACT.md) 的"仍需框架/部署侧处理"）。

有效 SRV-ON 按手册 191 页取"物理异或虚拟"，物理该位为高会把有效输入翻成无效，所以第 5 步必须先证物理低；而故障只认驱动器自报的报警码与 `ERR` 位，不拿输入电平判故障。

## 型号参数

框架的实例配置（`device.json`）没有机械比例、方向、SRV-ON 归属和轮询节拍，这几项由型号参数文件给出：

```sh
cp device/drivers/l7p/driver/l7p.conf.example /etc/km3/l7p.conf
# 或 export KM3_L7P_CONF=/path/to/l7p.conf
```

整机创建时，`instance_id`、站号（`instances[].address`）、`limits`、`max_age_ms` 一律以实例配置为准并覆盖文件里的同名字段。停止策略批准不写在型号文件里：整机只认 `device.json` 的 `stop_policy_approved`，台架只认 `--stop-policy-approved`，文件里出现 `stop_policy_approved` 会被当成未知键拒绝。

12 个键缺一个就 `EInvalidConfig`；未知键、重复键、多余字符、越界值同样拒绝，没有默认值可回落。

## 整机接入状态

工厂入口 `Create` 已实现：校验端点逻辑名与实例一致、读型号参数、套用实例配置，然后构造 `ClimbDriver`；全程不打开端点、不发帧。

驱动侧形态已按真实硬件驱动对齐（与 `x6_plus` 同形），**不需要再改注册表或白名单**：

1. 已删除 `registration.json`——物理型号带描述文件会被 `tools/check-drivers.sh` 拒绝；
2. `device/CMakeLists.txt` 的硬件驱动标记区已加裸 `add_subdirectory(drivers/l7p)`；
3. `Registration()` 的 `software_only` 已为 `false`，host 允许它绑物理总线；
4. `device/cmake/Km3DriverRegistry.cmake` **不用动**：删描述文件后 l7p 不经过注册表聚合。

还差的是框架/部署侧四项（本任务不越界改，见 [CONTRACT.md](CONTRACT.md)）：

- `device/config/device.json` 要有 `l7p` 的 `instances[]` 条目（站号、`limits`、`max_age_ms`、`stop_policy_approved`）；
- `HostTransportFactory::CreateSerial` 需要真实实现——`runtime_pipeline.cpp` 调 `host.Start(...)` 时仍未传 factory，非软件总线会被拒绝（T00 缺口，T01 风机同样卡在这里）；
- 共享 HAL 的 `SerialDirectionMode` 需要一个"方向交给板载收发器"的取值：现有 `KernelRs485` 在 `ttyS3` 上必失败（无 DE/RE 引脚，`ioctl(TIOCSRS485)` 退化后第一帧即失去应答）。台架已用自带串口绕行，整机走的就是这一层，详见交付报告第 6.3 节；
- `rs485-1` 现在的 `115200` 与 L7P 的 `9600` 冲突，必须先解决。

在此之前，真实端口上的验证走台架（`device/drivers/l7p/tools/bench_l7p`），它直接构造同一个 `ClimbDriver`，不经过注册表与 Host。2026-11-13 已用它跑通只读采样（`快照: 有效 序号=1`，7 笔事务 0 超时），运动仍未执行。

## 离线测试

```sh
cmake -S device/drivers/l7p/tests -B /tmp/km3-l7p -G Ninja -DKM3_SANITIZER=none
cmake --build /tmp/km3-l7p -j4
ctest --test-dir /tmp/km3-l7p --output-on-failure
```

`test_l7p` 用新建 PTY 当从站，跑真实 `SerialRs485Device`（伪终端方向模式）与 Modbus codec；`test_l7p_bench` 用同一个夹具跑台架会话，断言只读路径的 FC06 计数为 0、型号文件里的批准位一律被拒；`port_modbus_pty_contract` 覆盖共享 codec 的固定黄金帧。ASan/TSan 各用独立目录配置。

## 台架

```sh
/root/km3/build/bench-l7p/drivers/l7p/tools/bench_l7p --port <串口设备节点>
# 默认只读；要运动就两个开关一起加：--allow-motion --stop-policy-approved
```

菜单选功能（1 快照 / 2 诊断 / 3 向上 / 4 向下 / 5 停止 / 0 退出），转速单位统一为 rpm。缺任一开关时整场不发一条 FC06，退出路径也不发停止。

参数、判据与安全兜底见 [tools/README.md](tools/README.md)。
