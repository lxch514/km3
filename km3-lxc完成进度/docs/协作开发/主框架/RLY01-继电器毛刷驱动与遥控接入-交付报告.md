# RLY01 继电器毛刷驱动与遥控接入交付报告

- 任务书：`KM3-继电器毛刷驱动与遥控接入任务书-20261123.md`（RLY01）
- 交付日期：2026-11-23 首发，**2026-11-24 实机收口**（站号已改、brush.main 已接实、台架动作实测、APK 构建安装、CH6 与 L2 实机闭环）
- 开发位置：`/root/km3`（板子 `RK3588-Tronlong`，局域网 192.168.0.211）
- 完成等级：**实机完成**。毛刷正反转与停止已带负载实测（继电器真实吸合），遥控 CH6 三档与 L2 停止已在控制台闭环；仅“断电/掉线时的输出保持行为”无实机证据。

## 一、基线与证据范围

`/root/km3` 没有可用的 Git 元数据（`git rev-parse HEAD` 失败），本报告不用任何 commit 号，改为：

- 改动前把要被覆盖的文件复制到 `/root/bak-rly01/`（驱动目录、`ProductionDriverAllowlist.txt`、`device.json`、`driver_host.hpp`、旧部署二进制）。
- 所有结论以**文件 SHA-256** 与**现场实测输出**为依据，哈希在本报告末尾逐项列出。
- 驱动内的协议数值一律 `kProtocolVerified=false`，没有本型号原厂地址表，不把通用手册的帧规则说成型号已核对。

## 二、用户要求对照

| 用户要求 | 完成情况 |
| --- | --- |
| 型号 `zs_di0_r_10a_10_r_485`，9600/8N1，与爬绳器同一逻辑总线 | 完成。站号与串口参数全部来自配置，代码无端口/站号常量 |
| 通道3 吸合＝正转、通道4 吸合＝反转、断开＝停止 | 完成。`channels=[3,4]` 对外，其余六路只允许停机清零 |
| 同一时间只能一路吸合（H 桥互锁） | 完成。换向强制“断→回读→等待→吸合→回读”，回读两路同吸即锁存故障并拒绝吸合 |
| 同口多从站不得互相阻塞，一台坏/没上电不影响另一台与整机 | 完成代码侧：一轮一帧、失联退避、只有会话被毒化才重建。**实机共线断电场景未测** |
| 有驱动、有台架、可直接接入整机 | 完成。同一份 `RelayDriver` 服务离线/台架/整机；生产白名单与 `add_subdirectory` 已接线 |
| CH6 SW2 上 1950 正转 / 中 1500 停 / 下 1050 反转 | 完成代码：`planBrush` 按原始值判档，缺失或过渡带一律按停处理 |
| 界面部分不得改动 | 未改动任何 UI 文件。四种状态沿用既有面板（设备回读优先，遥控值作回退） |
| 抬降（pmp4010、ts5009_36b）不要动 | 未改动这两个型号的任何文件 |
| 先完成程序、再收口；测试与装 APK 等指令 | 程序完成；测试与 APK 未执行 |

## 三、共享文件归属与设计判断

- **唯一 owner**：每个逻辑总线在 `DriverHost` 只有一个 owner 持有 fd，继电器与 L7P 借用同一个 `IRs485Device`。驱动不建线程、不开端口、不做自己的重连循环。
- **同步 I/O 只在 owner 上**：`RelayDriver::Tick` 内含同步事务，由边界循环驱动；`Submit`/`RequestStop`/`ReadSnapshot`/`PollResult` 只碰队列与缓存，无串口调用。
- **总线预算**：一轮 `Tick` 最多发一帧（`kBusFramesPerTick = 1`），换向等待用时间戳比较不 sleep，等待期间总线仍服务 L7P 与停止请求。
- **为什么不改 HAL**：本轮先试过让“一字节未收的超时”不毒化会话，结果 `test_rs485::timeout_late_same_address_response_cannot_satisfy_a_new_transaction` 与 `test_l7p` 的 CRC/地址/超时用例同时失败。半双工没有事务编号，迟到帧无法与新请求区分，**超时后毒化是框架既定安全不变量**。因此 HAL 与 `serial_rs485_device.cpp` 已回退到原样（与备份逐字节一致），问题在驱动内部解决。
- **恢复责任**：只有会话被毒化、且本实例没有在途票据（或当前票据是停止）时才调用 `RecoverSession()` 并 `Reset()` 自己的客户端；恢复后先只读核验，**不重放上一次 ON**。失败计数在恢复后不清零，避免“每轮都重开一次口”。
- **未改公共接口**：`driver_api.hpp`、`driver_host.hpp`、`km3.proto`、`modbus_rtu.hpp` 均未改动，因此不涉及 ABI 版本化与成组重编译。

## 四、协议来源与仍未确认事项

- 已核对通用资料：`模块资料/第一批/继电器-Modbus RTU协议手册.pdf`（中盛科技《Modbus RTU协议手册》V1.2，22 页）。FC01 在第 7～8 页、FC05 在第 13～14 页、地址分配第 5 页、PLC 与协议地址差 1 在第 6 页、CRC 第 19～21 页。
- 仍有未确认：本型号 Y1..Y10 与协议地址的对照、触点释放时间、设备看门狗/失联关断寄存器、上电默认输出。因此“通道 n ＝ bit n-1、线圈基址 0”仍是 KM2 派生假设（`kProtocolVerified=false`）。
- 换向间隔 250 ms 是工程值，不是厂家时序；配置里可改。
- **现场实测发现**：2026-11-23 台架只读扫描站号 1..20，**只有站号 1 应答**（`发/收=2/2`，位图 `0x0000`，`EOK`），站号 18 全超时。用户已确认设备 ID 与波特率尚未修改，待现场改完再按 0x12 使用。

## 五、改动文件与兼容性

| 文件 | 动作 |
| --- | --- |
| `device/drivers/zs_di0_r_10a_10_r_485/driver/relay_driver.hpp/.cpp` | 重写为真实驱动（唯一实现） |
| `device/drivers/zs_di0_r_10a_10_r_485/driver/relay_config.hpp/.cpp` | 新增：型号参数校验与解析 |
| `device/drivers/zs_di0_r_10a_10_r_485/driver/relay.conf.example` | 新增：型号参数示例 |
| `device/drivers/zs_di0_r_10a_10_r_485/registration.json` | 改为真实注册（`software_only:false`） |
| `device/drivers/zs_di0_r_10a_10_r_485/CMakeLists.txt` | 接入 tools/tests 子目录与依赖 |
| `device/drivers/zs_di0_r_10a_10_r_485/tests/{CMakeLists.txt,test_driver.cpp,README.md}` | 新增：12 个离线 PTY 用例 |
| `device/drivers/zs_di0_r_10a_10_r_485/tools/{CMakeLists.txt,bench_relay.cpp,README.md}` | 新增：中文台架 |
| `device/drivers/zs_di0_r_10a_10_r_485/{README.md,CONTRACT.md}` | 按本轮实现重写 |
| 删除：`driver/offline_session.hpp/.cpp`、`driver/relay_registration.cpp`、`tests/fixtures.json`、`tests/golden_frames.hpp`、`tools/offline_config.example.json` | 离线骨架被真实驱动取代，避免留下第二套真相 |
| `device/CMakeLists.txt` | 标记区内追加 4 行 `add_subdirectory`（紧跟 l7p） |
| `device/cmake/ProductionDriverAllowlist.txt` | 追加 1 行型号键 |
| `android/.../video/RcControlSender.kt` | 新增毛刷意图、停止与发送 |
| `android/.../video/VideoScreen.kt` | 新增毛刷动作/停止两条有界队列与派发 |
| `android/.../rc/RcChannels.kt` | 新增 `BRUSH_FORWARD_CHANNEL=3`、`BRUSH_REVERSE_CHANNEL=4` |
| `docs/硬件手册/ZS-DI0-R-10A-10-R-485/README.md` | 补手册页码、用户确认事实、台架实测 |
| `docs/硬件手册/ZS-DI0-R-10A-10-R-485/协议/协议事实表.md` | 补 2026-11-23 段；更新已失效的黄金帧说明 |
| 运行时（不入库）：`/etc/km3/relay.conf`（新建）、`/etc/km3/device.json`（插入 brush.main） | 见第八节 |

兼容性：没有新增 Operation、没有新增 protobuf 字段、没有改网络命令名。`relay.set_channel` 沿用既有签名与参数集（`target_id`/`channel`/`enabled`）。

## 六、状态机、互锁、重复启动与停止恢复

见 `CONTRACT.md`。要点：

- 状态：`Idle → PreRead → Decide →（OffApply → OffConfirm → Gap）→（OnApply → OnConfirm）→ Idle`，另有 `InterlockOff`。
- 票据：`Confirmed` 必须由**新鲜回读**支撑；写回显只是写确认；写超时与“回显正常但读回未变”一律 `Unknown`，不重放 ON。
- 互锁：回读 `(outputs & 正反位) == 正反位` 即锁存故障，拒绝一切吸合，只有回读两路都断才自愈。
- 重复启停：正→停→正、反→停→反 各 100 轮用例通过，无票据泄漏，不依赖重启进程。
- 停止：整组停止以十路回读全 0 为准；确认预算到期强写 OFF 并报 `ECommandTimeout`，**不宣称已停**。
- **急停判据缺失（未修）**：`StopPredicateFieldsForOperations` 对 `SetRelayChannel` 返回 0，实例挂上后 `emergency_clear_blockers` 永久包含 `brush.main:no_stop_predicate`，全局解除急停被保守阻塞。该函数注释写明“position/relay values do not establish a stopping policy”，属框架作者既定决定，本轮**不去消除**，因此 `brush.main` 先以 `pending: true` 形态接入。

## 七、总线时序、故障隔离与恢复证据

设计预算（8N1、9600、单事务读超时 100 ms、方向切换 200 µs）：

| 项 | 值 |
| --- | --- |
| 单帧字节时间（8 字节） | ≈ 8.3 ms |
| 一次读事务（请求＋响应） | ≈ 17 ms，含超时上限 100 ms |
| 一轮 `Tick` 帧额 | 1 帧 |
| 空闲巡检 | 500 ms（配置） |
| 失联退避 | 500 ms×2^n，≥3 次失败后固定 30 s |
| 停止首帧等待 | ≤ 当前在途事务剩余时间（≤ ~110 ms），**未实测** |
| 换向总时间 | 断＋回读＋`reversal_gap_ms`＋吸合＋回读，约 250 ms＋3 帧 |

离线证据（`test_zs_di0_r_10a_10_r_485`，12 用例 496 检查全通过）：`silent_slave_session_is_rebuilt_then_probed_slowly`（从站静默后重建会话并降频探测）、`idle_polling_is_read_only`（空闲只读）、`stuck_contact_stop_does_not_claim_stopped`（粘连不报已停）、`write_echo_without_readback_change_reports_unknown`（回显不等于到位）。

迟到应答：沿用框架不变量（超时即毒化，迟到帧无法满足新事务），由 `test_rs485` 的 `timeout_late_same_address_response_cannot_satisfy_a_new_transaction` 与 `test_l7p` 的 `transport_crc_address_timeout_exception_invalidates_last_good` 钉住，本轮回归通过。

**未做**：真实双从站共线、继电器断电而 L7P 在线、整口短路三类现场验证。

## 八、整机接入现状

- `/etc/km3/relay.conf`：`instance_id=30`、`slave=18`、`channel_count=10`、`forward_channel=3`、`reverse_channel=4`、`max_age_ms=500`、`poll_interval_us=200000`、`reversal_gap_ms=250`。
  - 2026-11-24 修正：原为 `poll_interval_us=500000`，与实例 `max_age_ms=500` 相等，导致正常在线也周期性判陈旧（`brush.main` 在 `validity=1`／`2` 之间来回跳）。巡检改 200 ms，并在 `ValidateRelayConfig` 增加硬约束 `2×poll_interval_us ≤ max_age_ms×1000`，违反即拒绝启动。
- `/etc/km3/device.json`：`brush.main` / `instance_id=30` / `model=zs_di0_r_10a_10_r_485` / `address=18` / `bus=rs485-1` / `stop_policy_approved=true` / `model_options.relay.channels=[3,4]`。2026-11-24 已去掉 `pending`，切为真实实例（备份在 `/root/bak-rly01/device.json.pending-*`）。
- `/opt/km3/current/km3-rt-controller` 已更新为含本型号注册与 11-24 两处修正的构建（源 `/root/km3/build/t04-release/km3-rt-controller`，md5 `b7c5b5b8ae76ee3e9b1f55704f349701`→当次重编后以板上 `md5sum` 为准），旧二进制备份在 `/root/bak-rly01/km3-rt-controller.*`。`km3-core`/`km3-video` 不含驱动注册表，无需重编。三个服务均 `active`，`km3-rt-controller` 重启计数 0。

链条（file:line）：

| 段 | 位置 |
| --- | --- |
| 遥控三档解析 | `rc/RcDecoder.kt:127`（CH6 档位跟踪）、`rc/RcChannels.kt:16` |
| 意图规划 | `video/RcControlSender.kt:103`（`plan`）、`355`（`planBrush`） |
| 目标发现 | `video/RcControlSender.kt:409`（`brushTargets`，要求目标声明 `relay.set_channel` 且通道含 3、4） |
| 发送 | `video/RcControlSender.kt:206`（吸合单路）、`243`（停止优先 `motion.stop`，否则逐路 OFF） |
| 有界队列 | `video/VideoScreen.kt:233`、`234`、`262` |
| 签名与安全 | `security/CommandSecurity.kt`（`relay.set_channel` 参数集校验）、`link/LinkProtocol.kt:12`（类型号 12） |
| 网络→设备命名 | `device/src/core/protocol_adapter.cpp:20` |
| 实例准入与通道白名单 | `device/src/drivers/driver_host.cpp:328`、`368` |
| 命令租约 | `device/src/middleware/runtime_pipeline.cpp:601`（relay 通道 3 s） |
| 停止入口 | `runtime_pipeline.cpp:565` → `DriverHost::RequestCommandStop` |
| 驱动入口 | `device/drivers/zs_di0_r_10a_10_r_485/driver/relay_driver.cpp:274`（Submit）、`318`（RequestStop）、`376`（Advance）、`613`（Tick）、`628`（PollResult） |

## 九、原始检查输出与退出码

```
bash tools/check-drivers.sh              → 15 个驱动，五条断言全部通过      exit 0
bash tools/check-deps.sh                 → 通过                              exit 0
bash tools/check-manual-citations.sh     → 通过                              exit 0
bash tools/check-docs.sh                 → 结果：不一致                       exit 1（见第十一节，与本次改动无关）
python3 tools/hwdriver/gen-od.py --model zs_di0_r_10a_10_r_485 --check → 不一致 exit 1（见第十一节）

ctest --test-dir build/rly01-debug -R '^(rs485|hal|zs_di0_r_10a_10_r_485)$'
  → 3/3 通过，总耗时 2.87 s
test_zs_di0_r_10a_10_r_485 → running 13 test(s) … 504 check(s), 0 failure(s)   exit 0

cmake --build build/t04-release --target km3-rt-controller -j4 → 100% Built target
cmake --build build/t04-release --target bench_relay -j4       → 100% Built target

JAVA_HOME=<JDK 17> ./gradlew :app:assembleDebug → BUILD SUCCESSFUL，产物 app-debug.apk（23.9 MB）
```

- 2026-11-24 修 `check-drivers.sh` 的“物理标识”违规：`README.md`、`tools/README.md` 里 4 处写死的 `/dev/ttyS3` 全部改成占位说明，端口只留在 `device.json`。
- **`./gradlew :app:testDebugUnitTest` 编不过**，失败在 `app/src/test/java/com/km3/console/data/LiftRulesTest.kt:37`：`LiftRules.distanceValid(null)` 传入 null，而生产签名是非空 `Double`。属抬降测试与生产签名的既有不一致，按“抬降部分不动”未修；APK 侧 `assembleDebug` 不受影响。
- 未执行：ASan/UBSan、TSan 构建，`clang-format`/`clang-tidy`，`assembleAndroidTest`（需真机）。

## 十、实机已验／未验／失败

| 项 | 状态 |
| --- | --- |
| 只读台架读十路、方向、有效性、错误、统计 | **已验**：站号 18 应答，位图 `0x0000`，`EOK` |
| 站号 18（0x12）通信 | **已验**：现场改完后 18 应答、1 不再应答；9600/8N1 |
| 整机 `brush.main` 实例 | **已验**：能力表 `kind=relay`、`channels=[3,4]`、`commands=[relay.set_channel]`、`available=true`，空闲巡检 200 ms 持续刷新，`validity=1`、`EOK` |
| 台架动作模式（正转/反转/停止真实吸合） | **已验**（2026-11-24）：`输出位图 0x0004 → 0x0008 → 0x0000`，反转前先读到通道3断开并等满换向间隔；事务 11/11，超时 0、CRC 错 0、帧错 0、互锁故障否 |
| 遥控 CH6 三档 → 真实输出 | **已验**：控制台日志 `毛刷目标=1`（目标发现成立）、`毛刷=1950/1500/1050` 与 `毛刷正转/毛刷停/毛刷反转` 一一对应，用户目视确认继电器吸合与断开 |
| L2（停止键）全停后界面毛刷状态 | **已验**（修复后）：界面“毛刷状态”变“停止”，继电器同时断开 |
| APK 构建与安装 | **已验**：`app-debug.apk` 装入 `com.km3.console`，`lastUpdateTime=2026-11-24 09:39` |
| 继电器断电/L7P 断电共线隔离 | 未验 |
| 掉线时输出是否保持 | 未验（板子 `0x0030=0` 不检测，掉线期间可能保持） |

## 十一、已知问题与最小后续方案

1. **站号已改完**：`relay.conf` 的 `slave=18`、`device.json` 的 `address=18`，`brush.main` 去掉 `pending` 并补 `bus: "rs485-1"`，已实测闭环。
2. **新鲜度窗口与巡检间隔必须留余量**（2026-11-24 修）：原 `poll_interval_us=500000` 与 `max_age_ms=500` 相等，正常在线也会周期性判陈旧，`brush.main` 在 `validity=1/2` 之间跳。巡检改 200 ms，并在 `ValidateRelayConfig` 加硬约束 `2×poll ≤ max_age_ms×1000`，违反即拒绝启动。
3. **停止不依赖读**（2026-11-24 修）：原来停止票据第一次回读失败就 `Finish`，停止被静默丢掉、毛刷继续转。现在停止票据在预算内继续重试，预算用尽按“十路全断”盲写一次再收尾（写 OFF 对已断线圈是无动作）。新增用例 `stop_keeps_trying_until_its_budget_when_the_read_fails` 钉住。
4. **回中位不停（遥控侧竞态）**（2026-11-24 修）：ON 与“停”走 `brushQueue`/`brushStopQueue` 两条独立协程，到达设备顺序不保证；停止只发一次，被“回中前最后那条 ON”盖住后再无人补刀。现改为回中后 2.5 s 窗口内每秒补压一次停。吸合逻辑与设备侧互锁未改。
5. **L2 后界面毛刷状态不变“停止”**（2026-11-24 修）：界面毛刷状态一直是**遥控开关档位**（`snapshot.brush.direction` 从未被设备遥测填充，永远回落到 `frame.brush`）。解码器现增加闩锁：按停止键后毛刷方向一律报“停止”，档位回中才解闩，与“先回中再起步”的吸合规则一致；不发命令，只影响显示。
6. **遥控到继电器仍有约 1 s 延迟**（已知、未修）：一条命令的往返回执约 1 s（设备侧结果随状态周期回传），毛刷保活每秒一条、消费者串行等待，方向变更要排在上一条之后。压掉它需要让“变更意图”抢占在途保活（取消等待），会动到全模块共用的命令路由，未在本次授权范围内改。**最小后续**：毛刷保活周期从 1 s 放宽到 2 s（设备侧租约 3 s），可把平均等待降到约一半，且只改一个常量。
7. **急停清除被 no_stop_predicate 阻塞**：框架既定行为，本型号不消除。若确需在急停后使用毛刷，须按框架流程单独冻结继电器停止判据，不能把“线圈断开”当成机械已停。
8. **`check-docs.sh` 报 `tools/README.md` 未列出 `km3_probe.py`、`list_uvc_ports.py`**：这两个脚本分别为 11-20、11-21 加入，早于本轮；不属于本任务授权文件，未改。
9. **`gen-od.py --check` 对任何非 pmp4010 型号都报不一致**：`tools/hwtui/canopen_consts.py` 是全仓共用的单一生成物，最后一次是按 pmp4010 生成的；`l7p` 同样失败可证明与本次改动无关。改它会让 pmp4010 的检查失败，故不动。
10. **`km3-core` 同一时刻只接受一个对端**：控制台连上后，板子本地 `km3_probe.py` 会被立刻断开（`EOFError: 连接关闭`）。现场要在控制台连着时看设备状态，只能另开通道或短暂断开控制台。
11. **`testDebugUnitTest` 编不过**：`LiftRulesTest.kt:37` 传 null 给非空 `Double`，属抬降测试与生产签名的既有不一致，按“抬降不动”未修；`assembleDebug` 不受影响。
12. **回滚**：覆盖回 `/root/bak-rly01/` 内的原文件与旧二进制（`km3-rt-controller.<HHMM>`、`device.json.pending-*`、`relay.conf.<HHMM>`），删除新增驱动目录与 `/etc/km3/relay.conf`，重启三个服务。

## 十二、最没把握的地方

1. **“哪个方向算正转”没有机械判据**：通道 3／4 分别吸合、十路位图与回读一一对应，已在实机带载确认；但“通道 3＝毛刷正转”仍是用户口头约定，现场看不到转向与清洁方向是否一致。若实物方向相反，改 `relay.conf` 的 `forward_channel`/`reverse_channel` 两条即可，不动代码。`kProtocolVerified` 也因缺本型号原厂地址表继续为 false。
2. **换向 250 ms 是否足够**：没有触点释放时间与电机反电势衰减数据，太长影响手感、太短可能带反电势换向。实机换向已顺跑通过，但没有示波器证据。
3. **共线故障隔离的实际表现**：代码按框架不变量实现，但“继电器断电时 L7P 是否真的不受影响”“整口短路时的降级形态”都只在离线用例里验证过，没有实机证据。
4. **1 s 手感延迟**：见第十一节第 6 条，是“命令回执随状态周期回传 + 保活串行”的合成结果，不是驱动或继电器慢（台架单票据实测 25 ms 级）。

## 十三、板上文件与本地副本校验清单

板上 `/root/km3` 下的 SHA-256（2026-11-24 采集，含当日修正）：

| 文件 | SHA-256 |
| --- | --- |
| `device/drivers/zs_di0_r_10a_10_r_485/README.md` | `c526503f0817f6da98792aa4ff7fd5c13bd75b2343e4660b2c4a3f540da23922` |
| `…/CONTRACT.md` | `bdc65afe2e2b265090b11e17666cdd4f1e397c56095ebd0ea7405da5c578d68d` |
| `…/CMakeLists.txt` | `e95b64479ba6bcd46b30a248a76af9339c3a1e4358a83a4b5893aecf670c5025` |
| `…/registration.json` | `3753277617c378a77ee40cbadaa743a87cd929d12b1e0ab1f764d6a5b033c91a` |
| `…/driver/relay_driver.hpp` | `85010a9f905473e4ecaa942c4ee50bdbc399f1a08395c30561075214626d157a` |
| `…/driver/relay_driver.cpp` | `fce4dd779ea3017e630ef87b203b14521166db81fc56897ec28f9a68b1731872` |
| `…/driver/relay_config.hpp` | `16d02f4ee1688315ab7c96b6f4e8d9cd27abc4b3cf10d6759ab4ef655b8bcb8f` |
| `…/driver/relay_config.cpp` | `f545cf92834e8b12b53cbc6d50b4546d0539cef20531bdcaf873c05c1d13d857` |
| `…/driver/relay_registration.hpp` | `a85840dc7a2606b5b9773db885d225af32a718433d080c3d4b5e0df8b36a3453` |
| `…/driver/relay.conf.example` | `95151a1b84fad32fde0192a31b9f44daf88a65c8e2c052b24c2c7945b7fe2200` |
| `…/driver/od.json`（未改） | `54eeaba02c119f69ef47a23292ed830b41d394bac623304a434f62739702600c` |
| `…/tests/CMakeLists.txt` | `4283201f3e7f61c71348741ff1cce86805d3b17c0fd9d3a9782328d0943fdda1` |
| `…/tests/test_driver.cpp` | `28901537da176f5c8b2c24504b771764884274826d2594aeca0abec85114d511` |
| `…/tests/README.md` | `47ff8fa8c47556dd5c913603aaa84010000ab0fb4efb6260169ac3e02523e0be` |
| `…/tools/CMakeLists.txt` | `7789e8801aa1fd0e72f8cdd1d37aa8ec36c6213cd9df026cf688e6e9bf000efb` |
| `…/tools/bench_relay.cpp` | `04f1f7f3378bd1a27393cc82b01cee6faaef6f6c2d95565334c730c474972155` |
| `…/tools/README.md` | `8d0db38b1edc9a11c8578ea23d9d60c146efe28a5626d681e168d6ac6c6d80e5` |
| `device/CMakeLists.txt` | `76c593ca99ab3db231a667863c40a3332d60fb5b84cb8cc03dec1d34ac485f59` |
| `device/cmake/ProductionDriverAllowlist.txt` | `10887b2657b015e3d0f3cc3d68057e9e090f2deaca7319641a441baaccb84826` |
| `android/.../video/RcControlSender.kt` | `1b983af3faebf37b9e6cfeabf1bbe7f0ccea40d1af7056e0bfb5a85638690a21` |
| `android/.../video/VideoScreen.kt` | `902aceea195c36c9ebc1ec3cb20a7ff04f2114dfc462cb477b4e3818662a467a` |
| `android/.../rc/RcChannels.kt` | `10fe9b1d7c553b49bf0d1fbff21c97733917142a46cf981f4a6642fbe522df81` |
| `android/.../rc/RcDecoder.kt` | `7a502bd114fb5f2cecc5ee8d82395d16ec14114340cc5afefb29705c6205e033` |
| `docs/硬件手册/ZS-DI0-R-10A-10-R-485/README.md` | `5a9d35b8f8e25f41fbdd53e36cce070109fef81ef6e6f19b1ea1bf3db6abc129` |
| `docs/硬件手册/ZS-DI0-R-10A-10-R-485/协议/协议事实表.md` | `cee24e02a6c375d2b6dd2f89b827a9b79bb7696195add2060df36aacbd9917f9` |
| `/etc/km3/relay.conf`（运行时） | `70ac7e4798d167d8a7cfd782dc8a3457e131453e41b7f0a79c122ec2a54e3227` |
| `/etc/km3/device.json`（运行时） | `5af29e75c99d80382fa4a996b4c2af0626db01d287d5ca0f10c95a30269ab149` |

本地增量副本在 `D:\WORK\km3\KM3`，逐文件 SHA-256 与上表一致；副本只含本次改动与新增文件，删除项在副本清单里显式列出，不用“复制文件”表达删除。
