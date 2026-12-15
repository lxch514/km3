# x6_plus —— 推进风扇（好盈 HW-UAVCAN 电调）驱动

左右两台推进风扇电调的设备端驱动，接在框架注入的 CAN 端点上，对外只暴露
`IDriver` 接口（`SetThrusterPercent` / `RequestStop` / `ReadSnapshot` / `PollResult`）。

协议依据、证据等级、安全边界与待冻结参数见 `CONTRACT.md`。

> 目录名按型号族命名（好盈 X6 Plus 电调资料），协议层与型号无关，换子型号只需改 `CONTRACT.md`
> 第 0 节记录的参数。**按型号族命名不等于型号已确认**：具体型号/硬件版本/固件版本与手册的
> 匹配、`source_id=0x64` 仍未闭环；油门周期**已定论为手册 P19 的 2.5ms/400Hz**，
> 见 `CONTRACT.md` 第 0、6 节。
> 不要改成 `thruster`——会触发 `check-drivers.sh` 第 (b) 条误报。

## 目录职责

| 路径 | 职责 |
|---|---|
| `driver/x6_plus_protocol.hpp/.cpp` | 纯协议编解码：29bit ID、尾字节、14bit×4 油门打包/解包、MSG1/2/3 解码、状态位与百分比换算。不依赖框架任何头文件，可单独编译 |
| `driver/x6_plus_driver.hpp/.cpp` | `IDriver` 适配层：提交、停止、快照、结果事件、接收分发 |
| `driver/x6_plus_bus.hpp` | 按逻辑总线共享的组帧状态与加锁/取号入口；实例侧与注册侧共用，不对外暴露 |
| `driver/x6_plus_registration.hpp/.cpp` | 静态注册：模型描述、实例构造与销毁、接收分发函数、`Registration()` |
| `runtime/bus_issuer.hpp/.cpp` | 一条总线唯一的周期发射点：整形、组帧、一帧原子提交、上电/停车帧序。台架与整机共用同一份 |
| `runtime/bus_issuer_registry.*` | 按逻辑总线名托管发射点（固定槽位、不分配），供整机在 `PollResult` 里挂载 |
| `runtime/periodic_axis.hpp` | 发射点对"一路油门"的最小要求，使发射点可脱离驱动单独测试 |
| `tests/` | 零依赖离线测试（复用 `device/tests/test_harness.hpp`） |
| `tools/x6_plus.py` | 诊断工具（`--init` / `--test` / `--monitor` / `--selftest`），见 `tools/README.md` |
| `tools/bench_x6_plus.cpp` | 单模块实机台架 `bench_x6_plus`：不经过注册表与 Host，直接链驱动本体跑到真实 CAN 上 |

## 关键设计

- **左右不串路**：RawCommand 是广播帧，两台 ESC 的油门在同一个 7 字节负载里，靠各自的
  Throttle channel 取用。组帧状态按总线共享，单侧下发会带上对侧当前值。
- **单侧停机＝整组停机**：成对的推进单元不存在"只停一台"，任一侧 `RequestStop` 都让两路
  一起缓降到零，并按"自己起点 / 峰值起点"折算下行斜率，保证同一刻到零。不使用 Ready=0x55，
  那是广播失能（执行器门控），不是停车手段。
- **两台风扇只有一个目标**：整组目标与停车请求登记在总线共享状态上，任一侧 `Submit` 都作用
  到整组，两侧读到的永远是同一个数；上半层按固定周期重下同一目标（保持）不会解除停车请求。
  见 `CONTRACT.md` 第 7.8 节。
- **什么时候才允许给油**：两路都绑定、身份与遥测都就绪之前一律拒绝非零油门（零油门永远放行）；
  绑定失败不退回"自己发帧"的直发；停止一登记就置**组级锁存**，任何一侧的非零命令都被拒，
  且不能被另一侧的新命令清掉，只能 `ReleaseGroupStopLatch()` 且整组已在零位时解除。
  见 `CONTRACT.md` 第 7.9 节。
- **单侧失转/掉线＝整组停机**：任一路给了油门却转不起来、或遥测断流，整组一起缓降，
  快照降 `Fault`。判据挂在唯一发送点的周期点上，所以"某一路彻底没帧"也判得出来；
  实测最坏 700ms（确认窗 600ms + 一个 MSG1 上报周期）。同帧油门相等只证明**下发**同步，
  机械负载、掉电与惯性下的同步要靠新鲜 RPM/状态反馈与整机硬件安全链。
- **不自动使能**：构造、启动、析构都不发任何帧；使能与油门源选择属一次性置备。
- **保持语义**：目标没有时间上限——给一次就一直按这个值转，直到新命令或 `RequestStop`。
  同目标**且同截止时刻**的重复投递帧照发，但不产生新票据与事件；同目标、新截止时刻算新授权命令，
  必须有自己的票据与终态（否则它等的是上一张已结清的票）。
- **整机路径**：`Tick` 只补一帧额、推进就绪与故障判据（`driver_api.hpp` 明确 Tick 不得做 I/O）；
  挂发射点与按 2.5ms 组帧都在 `PollResult` 里做，两侧同帧落地。整机一次 Tick 只隔 1ms，
  节拍由发射点自己卡（实测 1 秒 399 帧），也不是每个 Tick 都发。
  台架自己建了发射点时本实例什么都不做，两条路径不会同时发帧。
- **卡死判别**：ESC 固件卡死会以异常高帧率重发**恒定**遥测，单看"收到帧"会误判为健康。
  驱动按"帧间隔 < 2ms 且载荷不变、连续 50 帧"判冻结，快照降 `Fault` + `quality=0`，
  有效样本时刻钉住不再推进。10Hz 与合法最高 250Hz 都不触发。
- **确认分层**：发送成功只报 `Sent`；`FeedbackReached` 要等 MSG1 回报的 PWM 达到目标。
- **事件不丢、停止不被队列卡住**：结果环 8 位里留 2 位只给停止路径，普通命令发送前必须能
  容纳"立即事件 + 终态预留"，装不下就拒绝且一帧不发；等待队列同理留 1 位给停止。
  `EventOverflow()` 恒为 0，非 0 即契约违反。见 `CONTRACT.md` 第 7.3 节。
- **两个时间戳分开走**：冻结时 `received_mono_us` 照常推进（帧还在来），`sample_mono_us`
  钉住（内容不推进），上层才能分清"没收到"与"收到但不推进"。见 `CONTRACT.md` 第 7.4 节。
- **油门以原始值为准**：快照的 `position_counts` 是电调实际收发的 14bit 原始油门值（0..8191），
  整机遥控与云端显示应该用它；`percent` 只是按满量程折算的展示量，为兼容框架语义保留。
- **实时纪律**：全部状态静态预分配，临界区是一把按总线的有界自旋锁，无动态内存、
  无文件 IO、无日志格式化、无阻塞网络、无无界重试。

## 整机接入

- 驱动侧的整机路径已就绪：`PollResult` 里挂唯一发射点并按 2.5ms 组帧、`Tick` 只补帧额不发帧、
  停止撤销目标、重连清非零目标。
- 落地还卡在三件不属于本驱动的事：内置注册表白名单（`device/cmake/ProductionDriverAllowlist.txt`
  目前只有 `pmp4010`、`p65max_s`）、整机传输工厂没有经典 CAN 端点（只实现 LYS USB-CAN）、
  `device.json` 没有 x6_plus 实例且 `can-1` 速率是 500000（ESC 要 1000000）。
- 逐项说明、门禁判据与越界清单见 `docs/协作开发/主框架/T01-推进风扇接入整机设计.md`。

## 单独构建与测试

集成后由 `device/CMakeLists.txt` 带动。单独验证编解码与适配层（不依赖板卡）：

```sh
g++ -std=c++17 -I device/include -I common/include \
    -I device/drivers/x6_plus/driver -I device/tests \
    device/drivers/x6_plus/driver/*.cpp \
    device/drivers/x6_plus/tests/test_x6_plus.cpp \
    device/src/common/clock.cpp -pthread -o /tmp/test_x6_plus
/tmp/test_x6_plus
```

结果只证明软件逻辑，不代表实机验证。

## 单模块实机台架

整机的注册表与传输工厂还没接通时，用 `tools/bench_x6_plus.cpp` 编译出的 `bench_x6_plus`
先把**驱动本体**跑到真实 CAN 上。它与整机走同一条代码路径（注册的
`create` / `receive_can` / `destroy` + `IDriver` 的 `Submit` / `RequestStop` /
`ReadSnapshot` / `PollResult`），因此这里验过的行为，整机接线后不用重验；它也是日后
接整机前唯一需要人工操作的那层外壳。

**假总线与真总线的分工**：`tests/` 用内存里的 `FakeCan`（`ICanDevice` 实现）验证驱动逻辑，
不产生任何物理证据；`bench_x6_plus` 注入的是真实的 `km3::SocketCanDevice`，收到的帧经
注册表的 `receive_can` 回灌给驱动，所以它证明的是"驱动本体 + 真总线"，但仍不是
"电调收到 + 风扇转动"——那一层要现场带载另验。

```sh
cmake --build <build> --target bench_x6_plus
# 链路必须先由人置好（台架不做 ip link set）：1 Mbit/s、loopback off
./bench_x6_plus --iface <CAN 接口> --address 257 --address 514
```
（接口名不写进本目录任何文件：`check-drivers.sh` 第 (e) 条禁止驱动目录出现物理标识，
物理接口名只在 `device/config/device.json` 里出现。）

`--address` 每给一个就是一个实例，编码是 `(油门通道号 << 8) | ESC 节点号`（上面是左 CH1
节点 1、右 CH2 节点 2）。**刚启动时是只读的，不会给油门**；就绪后在标准输入逐行下命令：

| 命令 | 作用 |
|---|---|
| `arm [秒]` | 授权油门发送；不给秒数就一直有效，直到 `stop` 或 `quit`；给了秒数才到期归零 |
| `raw <0..8191> [秒]` | 按协议原始油门值转动；不给秒数就**一直转，直到新命令或 `stop`**。**按缓起斜率走到该值**，400Hz 重发 |
| `raw 0` | 零油门保持（使能后的待机态），**按缓停斜率降到零**，400Hz 重发，不需要授权 |
| `stop` | 缓停到零后置停（安全方向，不需要授权） |
| `snap` | 打印一次快照（有效性、`命令raw`/`当前raw`、实测原始油门、电流、温度、丢帧、冻结标志） |
| `quit` | 缓停归零、销毁实例、退出 |

`raw` 的语义是"目标"，不是"脉冲"：给一次就一直按这个值转，与简易机的操作手感一致。
`arm` 也不再有默认窗口——不写秒数就是常开授权。

每条油门命令都会先回显"打在哪个实例、哪个通道、哪个节点、多少 raw"，再看票据结果；
发送被拒（结果环已满或总线忙）与"未授权"是两种不同的提示，不会静默丢弃。

台架的硬约束：不置链路、不改配置、不写文件、不发 Ready、不发 ThrottleSelect / Set ID /
改速率，不做自动复位与重试；油门有 14bit 量程校验与 `arm` 授权两道闸，只有显式给秒数才会到时归零。
**所有退出路径都先缓降**：`stop`、授权到期、保持到时限、遥测看门狗、`quit`、`Ctrl-C` / `SIGTERM`
统一先按缓停斜率降到零、再按住一小段零油门，不会把高油门留在总线上。
仍需人守在断电开关旁的理由是另一件事：程序被 `SIGKILL` 或板子掉电时，只剩 ESC 自己的
"油门信号丢失"保护兜底。长转期间建议用 `raw <值> <秒>` 给一个上限。

**缓起缓停是台架这一层的事，驱动里没有**。`SetThrusterPercent` 的语义是"立刻给这个值"，
驱动内插值会让 `Sent` 不再对应真实油门；`IDriver` 也没有周期钩子。整机侧要在自己的
周期重发处做等价实现（`CONTRACT.md` §4 第 10 条、§7 第 5 条）。

斜坡算法单独放在 `ramp/throttle_ramp.hpp`（header-only、无框架依赖、无分配无锁），
台架与整机共用同一份，不要各写一遍。**两台风扇是一个整组**：台架按逻辑总线建唯一的
`runtime::BusIssuer` 并绑定两侧，目标、整形、组帧、发送、停车都由它一处做，
`raw` 作用于整组、一帧带走两侧、两路共用一条斜率、同时到零——台架没有任何
"只给某一侧"的入口。整组缓降用同一个 `now`、同一个峰值起点，各路按自己的起点折算斜率，
保证同一时刻到零；逐台串行会让"1 号停了、2 号还在慢慢停"，高油门下本身就是危险。

## 风机驱动独立测试

从"编得出来"到"电调真的收到油门"，按这个顺序走。**现场无人值守时只做到第 ③ 步为止**，
之后每一步都要有人守在断电开关旁；油门值**不超过 500 原始油门**（约 6.1%）。

**① 编译台架**

台架单独用一份**不带 Sanitizer** 的构建：`device/CMakeLists.txt` 的 `KM3_SANITIZER` 默认是
`address`（`Debug + ASan/UBSan`），那是给单测与 CI 用的；400Hz 循环跑在插桩构建里，时序不是
真实形态，长跑结论也不可信。单测仍用原来的构建目录，互不影响。

```sh
cd <仓库根>
cmake -S device -B /tmp/b2 -G Ninja -DCMAKE_BUILD_TYPE=Release -DKM3_SANITIZER=none
cmake --build /tmp/b2 --target bench_x6_plus -j 4
# 产物：/tmp/b2/drivers/x6_plus/tools/bench_x6_plus
```

**② 置链路**（接口名从 `device/config/device.json` 的 `bus.can[].logical` 取，不要写死）

```sh
IFACE=$(python3 - <<'PY'
import json, sys
cfg = json.load(open("device/config/device.json", encoding="utf-8"))
for bus in cfg["bus"]["can"]:
    if bus.get("logical") == "can-1":
        print(bus.get("iface", ""))
PY
)
ip -details link show "$IFACE"             # 确认是它，且 bitrate 不是 1000000 才需要重设
ip link set "$IFACE" down
ip link set "$IFACE" type can bitrate 1000000 loopback off
ip link set "$IFACE" up
ip -details link show "$IFACE"             # 要看到 bitrate 1000000、ERROR-ACTIVE、loopback off
```

`ip -details` 里已经是 `bitrate 1000000`、`state UP`、没有 `loopback` 就不用重设，直接进第 ③ 步。
**这一步每台设备上电后都要重做一次**：`km3-can.service` 尚未安装，`device.json` 里 `can-1` 的
`bitrate` 还是 `500000`，两个都补齐之前，链路状态不会自己保持。

下面每一步的 shell 变量不跨块保留，用到接口名的地方都按这段重新取一次：

```sh
IFACE=$(python3 -c "import json;print([b['iface'] for b in json.load(open('device/config/device.json'))['bus']['can'] if b['logical']=='can-1'][0])")
BENCH=/tmp/b2/drivers/x6_plus/tools/bench_x6_plus
```

**②.5 链路基线**（1 分钟，不给油、不使能，只把接口 up 着）

先证明"这条线本身是干净的"，再谈给油。**这一步不过，后面全是白跑**：给油后出现的
`errno 105`、兜底停转都只是它的下游症状。

```sh
counter() { ip -d -s link show "$IFACE" | sed -n '/re-started/,+1p' | tail -1 | tr -s ' ' | cut -d' ' -f2-7; }
echo "起 $(counter)"     # re-started bus-errors arbit-lost error-warn error-pass bus-off
sleep 30
echo "止 $(counter)"
```

看的是**增量**：累计值跑了几天必然很大，没有意义。30 秒里 `error-warn` / `error-pass`
应该几乎不动（个位数）。11-12 实测到过的坏态是 30 秒涨 24~329 次，且**台架一帧都没发**——
这种增量只能来自总线本身，先查接线（两个物理端点各 120Ω、手拉手主干、双绞、共地），
不要改程序。

**③ 先只读跑，不碰油门**

```sh
"$BENCH" --iface "$IFACE" --address 257 --address 514
```

`--address` 编码是 `(通道号<<8)|节点号`：`257` = 左 CH1/节点 1，`514` = 右 CH2/节点 2；
只想测一台就只给一个。启动会打印"当前只读，不会给油门"，之后每秒一行快照。
此时看的是 `本秒收帧` 那一行，不是 `无遥测`。**三种长相都要认得**：

```text
# 链路干净（要的就是这个）：三条报都齐、各 10Hz
本秒收帧：节点1 MSG1=10 MSG2=10 MSG3=10  节点2 MSG1=10 MSG2=10 MSG3=10

# 链路在丢帧：只剩 MSG2，频率还忽高忽低 —— 先修线，别拿实测raw当判据
本秒收帧：节点1 MSG1=0 MSG2=1 MSG3=0  节点2 MSG1=0 MSG2=1 MSG3=0

# 什么都没收到：链路 / 节点号 / 电调没上电
本秒收帧：一帧都没收到
```

MSG1 在链路干净时是有的（`实测raw` 也会跟住目标），**只有链路差的时候才整段消失**；
早期据此写成"本电调只发 MSG2"是误判，已在 `CONTRACT.md` §7.5 更正。
所以 `MSG1=0` 不是"这台电调的正常现象"，而是"这一秒没收到"——先回去做 ②.5。
这一步不要给油门。也可以敲 `snap` 手动打一行。

**④ 电调上电**，人守在断电开关旁。

**⑤ 使能**（台架刻意不发 Ready，使能只走工具）

```sh
python3 device/drivers/x6_plus/tools/x6_plus.py --bus can-1 --enable --apply --enable-hold 3
```

`--bus` 要的是 `device.json` 里的**逻辑名**（`can-1`），不是物理接口名；给物理接口名会报
`device.json 里没有 <接口> 的 iface` 并退出，等于什么都没发。

`--enable` 现在是**先发 `0xAA` 使能、随后持续发零油门**：不给 `--enable-hold` 就一直保持到 `Ctrl-C`，
给了就只保持这么多秒，结束前再补 3 帧零油门。

**这一步必须用短的 `--enable-hold`、等它自己退出，不能让它和台架同时发**：两边都用
`source node 0x64` 广播 RawCommand，工具的 200 Hz 零油门和台架的 400 Hz 目标值会交替生效，
电调只取最后到的那一帧 —— 油门被反复拉回零，表现就是"`实测raw` 不跟随、电机一顿一顿"，
而且很难从现象反查到是两个发送方在打架。

想单独验证"持续零油门保持"这条功能本身，就别开台架，只跑这个工具看电调是否一直待机。

**⑥ 授权 + 给油门**（回到台架那个终端敲）

```text
arm 30
raw 0
raw 500
snap
```

`arm 30` 开 30 秒发送窗口（不给秒数就一直有效，直到 `stop`）；`raw 500` 不给秒数就一直保持，
写成 `raw 500 3` 则 3 秒后自动归零。台架会先回显"实例 / 通道 / 节点 / raw"。

要连续跑几分钟，起台架时就带上实时优先级，免得被板上的重负载挂起：
`"$BENCH" --iface "$IFACE" --address 257 --address 514 --rt-priority 50`。

**判据要一起看，不是某一个数字**：

| 看什么 | 正常值 | 说明 |
|---|---|---|
| `目标raw` | 等于你敲的 raw | 驱动侧目标装对了 |
| `实发=N/s` | 399~401，`拒` 个位数 | 400Hz 帧真的发出去了（队列 10 帧深，零星 `ENOBUFS` 属正常） |
| `断发=` / `最长=` | 0~3 ms / 100 ms 以内 | **距上一帧成功下发多久**，这才是"油门还在不在电调手里"（ESC 0.25 s 就丢） |
| `实测raw` | 跟住目标（raw 500 → 529~534） | 干净链路上 MSG1 会 10Hz 上报；MSG1 整段缺失时它恒为 `--`，那就先回去修 ②.5 |
| 总线载荷 | `candump -td -n 3 "$IFACE" \| grep 4E84`，第 1、2 字节按 14bit 打包 | raw 200 → `C8 03 20 ...` |

**5 分钟内不出现「安全兜底」、且 `断发` 一直在几毫秒、`最长` 小于 100 ms**，这一层才算过。
反过来说，只要出现兜底，它已经把"连续 N 帧失败 / 持续 M ms / 断发 K ms / errno"打出来了，
按那几个数就能分清是线还没好、还是软件真有问题——**先把那行原文留证**。

200 原始油门（2.4%）**低于电调启动点，电机不会转**，电流也还是 0.0A —— 这是正常的，
不要据此判断"没给上油"。要看真的转起来，得超过启动点油门，那属于带载测试，需单独授权与人在场。

**⑦ 收尾**

```text
stop
quit
```

`stop` 不需要授权（安全方向）；窗口到点、保持到时限、`Ctrl-C` / `SIGTERM` 都会**先缓降到零再按住零油门**。
只有被 `SIGKILL` 或掉电时才只剩 ESC 自己的"油门信号丢失"保护兜底，所以第 ④ 步的人必须在场。

**⑧ 安全兜底自检**（30 秒，可选但建议做一次，证明兜底是活的而不是"写了没生效"）

温度上限压到 20℃（实测 27~28℃），给 raw 200 应立即整组缓停：

```sh
echo -e 'arm 30\nraw 200 5\nquit' | "$BENCH" --iface "$IFACE" --address 257 --address 514 --temp-limit-c 20
```

期望看到 `安全兜底：电调上报温度超过上限；全部实例一起缓停归零并解除授权`，
之后 `命令raw=0`、`实发=0/s`。**看不到这一行就说明兜底没生效**，别当它存在。
默认阈值（105℃ / 35A / 连续失败 500ms 且 ≥40 帧 / 故障位 2000ms / 温流 3 秒）跑同样的 raw 200 则不应触发。

若先看到的是「实例 N 连续 … 帧下发失败、已持续 … ms」，那是**另一条兜底路径**（链路），
说明 ②.5 没做干净，或者线还没接好；先把链路修好再看温度这条，否则区分不开。

**⑨ 留证**：台架逐秒快照（目标/当前原始油门、电流、温度、`实发/s`、`拒=`、`他帧=`、冻结标志）、
`本秒收帧` 那一行、`x6_plus.py --monitor --seconds 30` 的帧率、ESC 状态字。
缺这些只是"我看它转了"，不算验收材料。

判断标准一句话：`本秒收帧` 一行全空 → 链路/供电问题，停在第 ③ 步；`实发` 明显不到 400 或
`断发` 上百毫秒 → 先看 `errno` 与 `拒=` 的**形态**：零星几次 `errno 105`（发送队列 10 帧深）
是正常的，**连续几十帧、持续几百毫秒全是 105** 就是总线发不出去，查接线（`error-warn` /
`error-pass` 增量、120Ω 两端各一、手拉手拓扑、双绞与共地），别改程序；
`实发=400/s`、`拒` 零星、`断发` 只有几毫秒、载荷对得上 → 这一层通过，再谈带载。
