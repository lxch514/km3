# /root/test 硬件模块独立测试程序

## 1. 测试前准备

### 1.1 先停掉整机自启动（本次开机临时生效）

```bash
systemctl stop km3-rt-controller.service km3-core.service km3-lift-field-capture.service km3-can.service km3-video.service
```

> 说明：以上五个单元确实都是 `.service`；在 `systemctl` 命令里后缀可以省略（systemd 会自动解析为同名 `.service`），但这里写全更明确。另一个 `km3-memlog.service` 是 static 且未运行，测试前不用单独停。

确认状态：

```bash
for u in km3-rt-controller km3-core km3-video km3-lift-field-capture km3-can; do printf "%s: " "$u"; systemctl is-active "$u.service" || true; done
```

如果希望重启后也不自动起整机，再按需执行（会影响整机正常运行，谨慎）：

```bash
systemctl disable km3-rt-controller.service km3-core.service km3-video.service km3-lift-field-capture.service km3-can.service
```

### 1.2 拉起所有 CAN 为 1M

```bash
cd /root/test
./bring_up_can.sh
```

脚本会做：

- `can0`、`can1` 设为 `1Mbps`，并带 `restart-ms 100` 自恢复；
- 检查六叶树 USBCANFD 是否识别、SDK 是否存在、租约是否被占用；
- 启动陀螺仪、两路超声波和液压采集，已有采集进程时直接复用。

六叶树两个 CAN **不是 Linux 网络接口**，不能用 `ip link` 配置。速率在对应测试程序启动时设置：

- `ch0`：P65MAX-S，CAN FD 仲裁段 1Mbps / 数据段 5Mbps，由 `./p65max_lift_test` 配置；
- `ch1`：PMP4010 / IM57EC20，经典 CAN 1Mbps，由 `./pmp4010_lift_test` 或 `./im57ec20_step_test` 配置。

同一时间只运行一个占用同一物理通道的程序。

### 1.3 统一终端外壳 km3_tui.sh（可选）

`km3_tui.sh` 只调用下面各模块已有的测试程序，不修改它们本身：

```bash
./km3_tui.sh prep              # 停整机服务 + 拉起 CAN
./km3_tui.sh init              # 建 tmux 会话 km3test
./km3_tui.sh start gyro        # 启动某模块；也可用 start all
./km3_tui.sh start pmp
./km3_tui.sh send pmp "1 5 20" # 向该模块菜单发送命令
./km3_tui.sh list              # 列出各模块状态
./km3_tui.sh watch             # 接入会话，Ctrl-b d 退出接入
./km3_tui.sh stop all          # 停掉全部模块并释放传感器串口
```

`stop all` 停掉陀螺仪、超声波和液压采集，并暂停网页后台对温湿度、外接编码器的串口轮询。下次执行 `./bring_up_can.sh` 或 `./km3_tui.sh start gyro` 时恢复采集。

模块名：`gyro relay pmp im57 p65 ts5009 hobbywing l7p`。`pmp`、`im57`、`p65` 共用同一只六叶树 USB-CAN，脚本会启动共享后台；继电器已改为 `/dev/ttyUSB1`，与陀螺仪 `/dev/ttyS3` 不冲突。

### 1.4 具体操作顺序（界面怎么出来）

1. 用 SSH **交互式登录**板子，不能用 `ssh root@... "命令"` 一次性执行：

   ```bash
   ssh root@192.168.1.47
   ```

2. 准备环境：

   ```bash
   cd /root/test
   ./km3_tui.sh prep
   ./km3_tui.sh init
   ```

3. 启动要用的模块：

   ```bash
   ./km3_tui.sh start gyro
   ./km3_tui.sh start p65
   ./km3_tui.sh start pmp
   ./km3_tui.sh start relay
   ./km3_tui.sh start ts5009
   ./km3_tui.sh start hobbywing
   ./km3_tui.sh start l7p
   ```

   `pmp`、`im57`、`p65` 三者同一时间只能开一个；切换前先 `./km3_tui.sh stop <当前模块>`。

4. 进入控制界面：

   ```bash
   ./km3_tui.sh watch
   ```

   屏幕下方会出现 tmux 窗口条：`summary gyro p65 pmp ...`。`summary` 每秒刷新 8 个模块的最新输出，这就是总览界面。

5. 切换和控制：

   - 鼠标点击底部窗口名即可切换（已开启鼠标）；
   - 或按 `Ctrl-b`，松开后再按 `n` / `p` 切下一个 / 上一个；
   - 进入某个模块窗口后，直接敲该程序的菜单，例如 PMP 窗口输入 `1 5 20` 回车；
   - 再点回 `summary` 看总览。

6. 不进入 tmux 也能发命令：

   ```bash
   ./km3_tui.sh send pmp "1 5 20"
   ```

7. 离开但不停止程序：`Ctrl-b`，松开后按 `d`。回来时再执行 `./km3_tui.sh watch`。

8. 测试结束：

   ```bash
   ./km3_tui.sh stop all
   ./km3_tui.sh kill
   systemctl start km3-can.service km3-core.service km3-lift-field-capture.service km3-rt-controller.service km3-video.service
   ```

### 1.5 浏览器 8 宫格控制台（推荐）

不想记 tmux 按键时，可以用 Web 控制台。它只是调用 `km3_tui.sh`，不修改任何测试程序。

在板子上启动服务（保持这个终端开着）：

```bash
cd /root/test
python3 km3_webui.py
```

在自己电脑浏览器打开：

```text
http://192.168.1.47:8080/
```

页面是 8 个框，每个框对应一个模块，显示部分已简化：

- 陀螺仪：保持原样，只显示横滚 Roll / 俯仰 Pitch / 航向 Yaw 最新值（度 + 弧度）。
- 继电器毛刷：四个按键 `正转 / 反转 / 停止 / 退出`，下面显示当前状态。
- PMP4010 可填功能编号、速度（mm/s）和行程（mm），单轴模式另填节点。卡片显示转发结果、复位、故障或到位状态，以及目标行程、各轴实测位移和速度。
- IM57EC20：三个按键 `离开 / 靠近 / 停止`，下面显示上次操作状态。
- P65MAX-S：保持原样，仍用原来的菜单输入框。
- TS5009：三个输入框 `功能（1~9）/ 速度（°/s）/ 圈数（圈）`，点“执行”；下面显示上次操作各参数，均带单位。
- 爬绳器：一个速度输入框（rpm），下面三个按键 `正转 / 反转 / 停止`，按键直接使用填写的速度。
- 风机电调：一个油门值输入框（0~8191），点“执行”会拉起 `can0 --live 0x01` 并下发 `[油门值] [油门值] 0 0`，油门按 每 0.1 秒 200 缓起；点“停”先发 `stop` 让程序缓降到零、再关窗口，最后补发一次 `--disable-ready`。

- 每个模块框的“启动 / 停”都保留；顶部有“准备环境 / 建会话 / 全部启动 / 全部停止 / 结束会话”。
- `pmp`、`im57`、`p65` 共用同一只六叶树 USB-CAN，三套测试可以通过共享后台同时在线。
- 关闭浏览器页面不会停止模块；测试结束必须点“全部停止”。
- 如有升级前仍运行的独占测试，先在对应模块正常退出，再重新从 WebUI 或脚本启动。最后一个共享测试退出后，后台空闲约 20 秒释放设备。
- 后续更新某个测试程序：只要**文件名不变**，覆盖对应二进制后，在页面上先点该模块“停”，再“启动”，WebUI 就会用新程序，不用改 WebUI。
- 只有新增/改名模块时才需要改 `km3_webui.py` 里的 `MODULES` 和 `km3_tui.sh` 里的 `exe_for()`，然后重启 WebUI；改 WebUI 自身代码也要重启。
- 当前新版 WebUI 也放在 tmux 的 `webui` 窗口运行；也可在启动终端按 `Ctrl+C` 退出并释放端口。浏览器或别的终端按 Ctrl+C 不会关掉它。

如果 8080 被占用：

```bash
KM3_WEBUI_PORT=8081 python3 km3_webui.py
```

如果报 `Address already in use`，先查占用并清掉旧进程，或直接换端口：

```bash
ss -lptn "( sport = :8080 )"
kill <上一步查到的PID>
```

该页面仅限现场内网使用。

---

## 2. 各测试程序运行方式

### 2.1 WTGAHRS02A 陀螺仪

```bash
./wtgahrs02a_attitude_logger
./wtgahrs02a_attitude_logger --selftest
```

- `/dev/ttyS3`，站号 `0x65`，9600 8N1，每秒记录一行横滚/俯仰/航向角（度 + 弧度）。
- 日志固定为 `/root/test/docs/wtgahrs02a_attitude.txt`，多次运行追加，只在文件为空时写表头。
- `Ctrl+C` 停止；独占 `/dev/ttyS3`，继电器毛刷已改到 `/dev/ttyUSB1`，两者不再冲突。

### 2.2 PMP4010B 机身抬降

```bash
./pmp4010_lift_test
./pmp4010_lift_test --help
```

- 六叶树 `ch1`，经典 CAN 1Mbps；节点 1/2 前机身，3/4 后机身；组内镜像安装，程序先完成全组准备，再连续下发镜像等速启动帧；CAN逐帧发送存在帧间时间差。
- 菜单 `1` / `2` 控制 1、2 号轴伸出 / 缩回，`3` / `4` 控制 3、4 号轴伸出 / 缩回，`6` / `7` 控制四轴伸出 / 缩回。`5` 全停，`8` 单轴，`9` 四轴故障复位，`0` 停止并退出。
- 组控格式为 `菜单编号 [速度mm/s [行程mm]]`。组控速度填正值，省略时默认 5 mm/s。填行程时执行定距动作，省略行程时连续运行。
- 单轴格式为 `8 节点 带符号速度 [行程mm]`。按 5 mm/s 举例，1、2、3、4 号轴伸出分别输入 `-5、+5、+5、-5`，缩回取反。
- 现场四轴伸出的编码器位移均为负，缩回为正。组控按菜单编号使用这一方向，网页显示各轴的编码器位移。
- 默认启动宽限 1 s，组内偏差持续 1.5 s 会触发整组快停。位置差阈值为 2 mm 加一个采样周期的设定位移，速度差取 2 mm/s 与设定速度一半中的较大值。到位核对使用 0.2 mm 和 0.3 mm/s 容差。
- 日志固定为 `/root/test/docs/pmp4010_操作记录.txt`，中文、追加。日志里的“操作1/操作2”是进程内递增编号，不是菜单编号。
- 与 `im57ec20_step_test`、`p65max_lift_test` 共用同一只六叶树 USB-CAN。需要同时在线时，从 WebUI 或 km3_tui.sh start 启动。

### 2.3 P65MAX-S 使能 / 失能

```bash
./p65max_lift_test
./p65max_lift_test --selftest
```

- 六叶树 `ch0`，CAN FD：仲裁段 1Mbps、数据段 5Mbps；节点 1/2 前机身，3/4 后机身。
- 菜单：`1` 前机身失能、`2` 前机身使能、`3` 后机身失能、`4` 后机身使能、`5` 四个全部失能、`6` 四个全部使能、`0` 退出。
- 每次操作后终端打印四个节点的状态；本程序不写日志文件。
- 与 `pmp4010_lift_test`、`im57ec20_step_test` 共用同一只六叶树 USB-CAN。需要同时在线时，从 WebUI 或 km3_tui.sh start 启动。

### 2.4 TS5009-36B 四电机

```bash
./ts5009_group_test
./ts5009_group_test --help
```

- 使用 Linux `can1`（脚本已设为 1Mbps），节点 1~4。
- 菜单：`1` 刮条伸、`2` 刮条缩、`3` 毛刷伸、`4` 毛刷缩、`5` 全停、`6` 单轴、`7` 四台伸、`8` 四台缩、`9` 四台故障复位、`0` 退出。
- 格式：`1 [速度 [输出轴圈数]]`；单轴：`6 节点 +/- [速度 [圈数]]`，例如 `6 1 + 5 0.1`。毛刷往返测试：`3 50 0.1`、`4 50 0.1`。
- 成组动作按 MWD 绝对目标 `0xA4` 背靠背下发；定程到位后保持目标，不自动发 `0x81` 取消位置目标。手动停止、故障和退出运动中才发 `0x81`。
- 已放宽判据：位置差 30°、速度差 10°/秒（或不小于目标 50%）、持续偏差 2s、启动宽限 3s、到位容差 1°、停止速度 1°/秒。
- 故障复位菜单 `9` 读取四轴故障并发送 `0x9B`；过温等真实故障仍在时需先排查负载和温度。
- 实测：`9` 清掉节点3的过温锁存后，`3 50 0.1` 与 `4 50 0.1` 节点3/4 均为 0.100 圈镜像往返，四轴无故障、速度归零，刮条未动。
- 日志固定为 `/root/test/docs/TS5009电机测试记录.txt`，中文、追加。

### 2.5 IM57EC20 吊点单步

```bash
./im57ec20_step_test
./im57ec20_step_test --help
```

- 六叶树 `ch1`，经典 CAN 1Mbps，节点 `0x05`。
- 菜单：`1` 离开一步、`2` 靠近一步、`3` 停止、`0` 退出。
- 默认每步 ±1000 原始计数，不换算毫米。
- 日志固定为 `/root/test/docs/IM57EC20吊点测试记录.txt`，中文、追加。
- 与 `pmp4010_lift_test` 共用 `ch1`，不要同时运行。

### 2.6 继电器毛刷

```bash
./relay_brush
./relay_brush --port /dev/ttyUSB1
./relay_brush --help
```

- 默认 `/dev/ttyUSB1`，9600 8N1，站号 18（0x12）。
- 菜单：`1` 正转、`2` 反转、`3` 停止、`0` 退出。
- 启动只读；退出、Ctrl+C、SIGTERM 时尽力停止。
- 独占 `/dev/ttyUSB1`，与陀螺仪的 `/dev/ttyS3` 不冲突。

### 2.7 好盈电调（SocketCAN）

```bash
./hobbywing_can --self-test-pack
./hobbywing_can --self-test-ramp   # 不接触 CAN，只推演 0→2000→0 的斜坡用时
./hobbywing_can can0 --get-id
./hobbywing_can can0 --ready
./hobbywing_can can0 --disable-ready
./hobbywing_can can0 --run 0x01 1000 1000 1000 1000
./hobbywing_can can0 --live 0x01
```

不带参数运行会打印完整用法，包括 `--set-id`、`--set-baud`、`--throttle` 等。改波特率需要断电重启电调后生效。

缓起缓停：`--run`、`--live`、`--throttle` 三个模式都走油门斜坡，默认每 0.1 秒调整 200 油门，0→2000 用 1 秒，2000→0 也用 1 秒；按 `Ctrl+C`、收到 `SIGTERM`，或在 `--live` 里输入 `stop`，都会先按同一斜率降到零，再连发 20 帧零油门并发送 `--disable-ready`。

`--live` 用法：

```bash
./hobbywing_can can0 --live 0x01     # 启动后等 2 秒零油门
2000 2000 0 0                        # 输入四通道目标油门，程序缓起到 2000
0 0 0 0                              # 改目标为 0，程序缓降到 0
stop                                 # 缓降到零后退出（也接受 s/q/quit/exit）
```

### 2.8 L7P 收线伺服（RS485）

```bash
./l7p_winder                              # 进入交互菜单（默认 /dev/ttyUSB0 9600 8N1 站号2）
./l7p_winder menu /dev/ttyUSB0 9600 2 8N1 # 显式指定串口参数进入菜单
```

菜单：

```text
1 正转 <速度rpm>  例如：1 30
2 反转 <速度rpm>  例如：2 30
3 停止
0 停止并退出
```

也可以继续用原来的命令行方式：

```bash
./l7p_winder fwd    /dev/ttyUSB0 9600 2 8N1 30
./l7p_winder rev    /dev/ttyUSB0 9600 2 8N1 30
./l7p_winder stop   /dev/ttyUSB0 9600 2 8N1
./l7p_winder status /dev/ttyUSB0 9600 2 8N1 8388608
```

默认 `/dev/ttyUSB0`、9600、8N1、站号 2，与现场接线一致；不再使用原来的 `/dev/ttyS0`、38400、8N2、站号 1。已实测 `1 30` 运行 2 秒后 `3` 停止，反馈速度 0、无报警、抱闸关闭。

---

## 3. 离线自检（不碰真实总线）

```bash
cd /root/test
./wtgahrs02a_attitude_logger --selftest
./pmp4010_lift_test --help
./p65max_lift_test --selftest
./hobbywing_can --self-test-pack
```

---

## 4. 测试完恢复整机

```bash
systemctl start km3-can.service km3-core.service km3-lift-field-capture.service km3-rt-controller.service km3-video.service
```

`km3-can.service` 会按 `/etc/km3/can.env` 重新把 `can0/can1` 设为 1Mbps。

---

## 5. 如需重新编译

```bash
cd /root/test
g++ -std=c++11 -O2 -Wall -Wextra -pthread hobbywing_can.cpp -o hobbywing_can
g++ -std=c++17 -O2 -Wall -Wextra -Wpedantic rs485_l7p_servo_winder_speed.cpp -o l7p_winder
g++ -std=c++17 -O2 -Wall -Wextra -Wpedantic ts5009_group_test.cpp -o ts5009_group_test
g++ -std=c++17 -O2 -Wall -Wextra -Wpedantic -I/root/km3/device/vendor/lys-sdk/include im57ec20_step_test.cpp -ldl -o im57ec20_step_test
g++ -std=c++17 -O2 -Wall -Wextra -Wpedantic -I/root/km3/device/vendor/lys-sdk/include pmp4010_lift_test.cpp -ldl -o pmp4010_lift_test
g++ -std=c++17 -O2 -Wall -Wextra -Wpedantic -I/root/km3/device/vendor/lys-sdk/include p65max_lift_test.cpp -ldl -o p65max_lift_test
g++ -std=c++17 -O2 -Wall -Wextra -pthread wtgahrs02a_attitude_logger.cpp -o wtgahrs02a_attitude_logger
```

## 6. 常用可调参数位置

现场调参只需要改下面几处，改完按第 5 节命令重新编译、覆盖二进制即可（文件名不变时 WebUI 不用改）。

| 用途 | 文件 | 位置 | 参数 |
| --- | --- | --- | --- |
| 风机缓起缓停斜率 | `hobbywing_can.cpp` | 第 47~49 行 | `RAMP_ENABLE` 总开关、`RAMP_STEP=200` 每档油门、`RAMP_PERIOD_MS=100` 每档毫秒 |
| 风机发帧周期 | `hobbywing_can.cpp` | 第 44 行 | `CONTROL_PERIOD_MS=20`（50Hz，不要小于 10） |
| PMP 到位/同步判据 | `pmp4010_lift_test.cpp` | 第 68 行 | `position_tolerance`、`speed_tolerance`、`position_gap`、`speed_gap`、`mismatch_time`、`grace` |
| TS5009 减速比与默认速度 | `ts5009_group_test.cpp` | 第 100 行 | `ratio=36`、`speed=5`、`timeout`、`poll` |
| TS5009 同步与到位判据 | `ts5009_group_test.cpp` | 第 101~103 行 | `position_gap`、`speed_gap`、`mismatch_time`、`grace`、`arrive_tolerance`、`settle_speed`、`stall_time`、`move_timeout` |
| 爬绳器串口与站号 | `rs485_l7p_servo_winder_speed.cpp` | 第 688~691 行 | `port=/dev/ttyUSB0`、`baud=9600`、`id=2`、`EightNOne` |
| 继电器串口与站号 | `relay_brush.cpp` | 第 246 行起 | `port=/dev/ttyUSB1`、9600 8N1、站号 18 |
| 陀螺仪串口与站号 | `wtgahrs02a_attitude_logger.cpp` | 第 44~47 行 | `kPort=/dev/ttyS3`、`kSlave=0x65`、`kBaud=9600` |

风机缓起时间算法：`时间 = 目标油门 / RAMP_STEP × RAMP_PERIOD_MS`。
默认 `2000 / 200 × 100ms = 1 秒`；改 `RAMP_STEP=400` 则 0→2000 只要 0.5 秒，改 `RAMP_STEP=100` 则要 2 秒。

---

## 本轮修复说明（2026-12-02）

- PMP4010 增加了菜单 `9` 故障复位并调整同步与到位判据。2026-12-03 的组控方向和单轴实测结果见 2.2 节。日志中的操作编号按本次进程的动作次数递增。
- TS5009：毛刷按 MWD 的绝对目标 `0xA4` 成组下发；到位后保持目标，不再自动发 `0x81` 取消位置目标；新增菜单 `9` 故障复位并放宽同步判据。`3 50 0.1` 与 `4 50 0.1` 已实测等速等路程镜像往返，刮条未动。
- L7P 爬绳器：默认值改为 `/dev/ttyUSB0`、9600、8N1、站号 2；`1 30` 运行 2 秒后 `3` 停止已验证，停止后速度 0、无报警。
- P65 / PMP / IM57：三者共用同一只六叶树 USB-CAN，`km3_tui.sh` 和 WebUI 均由共享后台统一打开设备。
- WebUI：8 宫格显示简化为按键和少量输入框；陀螺仪与 P65 保持原样，PMP/TS5009 显示带单位的上次操作摘要，爬绳器按填写速度正反转，风机改为 `--live` 持续给目标油门。
- 风机：`--run`、`--live`、`--throttle` 三个模式都走缓起缓停斜坡，默认每 0.1 秒 200 油门；`Ctrl+C`、`SIGTERM`、`--live` 里输入 `stop` 都会先缓降到零再失能油门。
- `km3_tui.sh stop` 改为先让程序自己停（菜单模块发 `0`、风机发 `stop`、陀螺仪发 `Ctrl+C`），再关窗口；WebUI 停风机后还会直接补发一次 `--disable-ready`。
- 退出 WebUI 页面不会自动停模块；测试结束必须点“全部停止”或在 WebUI 启动终端按 `Ctrl+C` 后确认模块已停。
