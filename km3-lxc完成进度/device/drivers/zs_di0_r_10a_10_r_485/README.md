# ZS-DI0-R-10A-10-R-485 继电器毛刷板

十入十出继电器板的 KM3 型号驱动，本机用途只有毛刷一路：通道3＋5 同组吸合＝毛刷正转、通道4＋6 同组吸合＝毛刷反转、停车＝十路输出全断开，正反组任意输出不得交叉吸合；半组回读同样视为故障。

同一份 `RelayDriver` 同时服务离线 PTY 测试、单模块台架和整机运行，没有第二套只给台架用的实现。

## 2026-12-04 双 H 桥接线变更

本节优先于下文保留的旧单路实现记录。外部仍只开放 `channels=[3,4]`：3 的 ON/OFF 控制正转组 3＋5，4 的 ON/OFF 控制反转组 4＋6；5、6 不单独开放命令。实例停止仍要求十路全断。

型号配置新增必填 `forward_pair_channel=5` 与 `reverse_pair_channel=6`。四个通道必须互异且连续，以便 FC0F 一帧只更新所属四路。现有 `/etc/km3/relay.conf` 需补齐这两项才能加载新驱动。

正常毛刷位图为正转 `0x14`、反转 `0x28`、停止 `0`。半组、交叉吸合均置互锁故障并执行四路 OFF，回读四路全断后解除。换向为四路 OFF、独立 FC01 确认、非阻塞等待、重新回读、整组 ON、独立 FC01 确认。ON 结果未知不重放 ON，转独立 OFF 收尾。FC0F 仅保证同次命令下发，不保证机械触点严格同步。

Android 按四路完整组解析方向、十路零解析停止；明确故障或非法组合立即未知。编译与离线 PTY 通过不代表已完成现场测试。

## 硬件与总线

| 项目 | 取值 | 性质 |
| --- | --- | --- |
| 型号键 | `zs_di0_r_10a_10_r_485` | 现有目录 |
| 通信 | Modbus RTU，9600、8N1 | 用户确认 |
| 逻辑总线 | `rs485-1`，与爬绳器 L7P 共线 | 用户要求 |
| 站号 | 任务书取 0x12（十进制 18） | 用户确认；见下方实测注记 |
| 正转／反转 | 通道3＋5 吸合／通道4＋6 吸合 | 用户确认 |
| 停止 | 十路全部断开（其余八路本机未用） | 用户确认 |
| 互锁 | 正反组不得交叉吸合，半组回读视为故障 | 用户要求 |
| 调试口／实机口 | 见部署配置的串口节点 | 只在 `device.json` 里，代码和文档都不写死端口 |
| 实例 | `brush.main`，`instance_id=30`，`type=relay`，`channels=[3,4]` | 集成登记 |

**站号实测注记（2026-11-24 台架）**：现场已把本台继电器从出厂 1 改成 18（0x12），`bench_relay` 扫描确认 18 应答、1 不再应答；波特率 9600、8N1，十路回读全断。驱动内不含站号常量：站号来自 `relay.conf` 的 `slave` 与 `device.json` 的 `address`，两者必须一致。

## 目录

```
driver/relay_driver.hpp/.cpp        型号驱动与 H 桥状态机（唯一实现）
driver/relay_config.hpp/.cpp        型号配置校验、解析与实例接线
driver/relay_registration.hpp       静态注册入口
driver/relay.conf.example           型号参数示例
driver/od.json                      未核对台账（不含可用常量）
tests/test_driver.cpp               18 个离线 PTY 用例
tools/bench_relay.cpp               中文台架
registration.json                   静态注册描述（software_only=false）
```

## 行为要点

- **同一事务串行**：一轮 `Tick` 最多发一帧，读用 FC01、毛刷四路写用 FC0F＋响应校验，其余停止清零沿用 FC05，写完必须再读回才算数；写回显只当写确认，不当输出已到位。
- **换向流程**：断开两路 → FC01 读到两路都断 → 非阻塞等 `reversal_gap_ms` → 重新核对最新意图 → 只吸合目标一路 → 读回确认。等待期间总线仍然服务 L7P 与停止请求。跨票据换向（正转→停止→反转）同样要等满间隔，同向重启不等待。
- **互锁**：一次回读看到通道3、4 同时吸合即置 `interlock_fault`，此后拒绝一切吸合，只有回读两路都断才自动恢复；同吸的断开不设宽限，在途票据走 `InterlockOff`，空闲时走最小写路径每轮写断一路。
- **停止**：整组停止要求十路回读全 0；确认预算用完仍不成立时强写 OFF 并报 `ECommandTimeout`，不宣称已停。通道本来只有 3 或 4 吸合时不会把十路全重写一遍。停止票据若以 `Unknown` 收场，没写完的 OFF 不跟着丢：转成独立位图由空闲路径继续写完（优先 3／4，写完或有界放弃），票据仍如实报 `Unknown`。
- **票据**：`Accepted`→`Sent`→`Confirmed`（`FeedbackReached`）／`Failed`／`Unknown`（`Unconfirmed`）。写超时按 `Unknown`，不重放 ON；同通道重复吸合只做一次读回确认，不重复写。
- **快照**：只声明 `measured.enabled`（3 或 4 有输出）与 `measured.output_bitmap`（逐路线圈回读，位图只在本轮回读成功时声明）。界面按位图显示正转／反转／停止，回读不可用时显示“未接入”而不是“停止”。
- **失联隔离**：连续失败后重建一次会话（`RecoverSession`＋`Client::Reset`），失败计数不清零；超过 3 次把巡检降到 30 秒，避免一台没上电的从站长期占住共用口。驱动只重建自己所在的那条总线，不碰别的实例。

## 配置

`relay.conf`（路径：`KM3_RELAY_CONF` 或 `/etc/km3/relay.conf`）：

| 键 | 范围 | 说明 |
| --- | --- | --- |
| `instance_id` | 1..65535 | 必须与 `device.json` 一致 |
| `slave` | 1..247 | Modbus 从站地址 |
| `channel_count` | 1..10 | 本机 10 |
| `forward_channel` / `reverse_channel` | 1..count | 对外命令入口，本机 3／4 |
| `max_age_ms` | 1..60000 | 快照新鲜度预算 |
| `poll_interval_us` | 1..1000000 | 空闲巡检周期，本机 200 ms；须满足 `2×poll ≤ max_age` |
| `reversal_gap_ms` | 1..60000 | 换向断开间隔，本机 250 ms（工程值，非厂家时序） |

`device.json` 中的实例（`pending: true` 表示只登记能力、不建 owner／快照，见下文）：

```json
{
  "instance_id": 30, "runtime_id": "brush.main", "inventory_id": "km3.brush.main",
  "model": "zs_di0_r_10a_10_r_485", "bus": "rs485-1", "pending": true, "address": 18,
  "max_age_ms": 500, "limits": {"max_percent": 0, "max_climb_speed_mps": 0},
  "completion_basis": "feedback_reached", "stop_policy_approved": true,
  "model_options": {"relay": {"channels": [3, 4]}}
}
```

放 `pending: true` 时必须同时去掉 `bus` 与 `model_options`（框架对 pending 实例只核身份，两者并存会被 `config` 拒绝）。当前板上的 `brush.main` 就是 pending 形态：能力表可见，但不建实例、不建快照，也不拖住整机启动；等站号改完再切非 pending。

## 构建与测试

```sh
cmake --build <build> --target km3_drv_zs_di0_r_10a_10_r_485 -j4
cmake --build <build> --target test_zs_di0_r_10a_10_r_485 -j4
ctest --test-dir <build> -R '^zs_di0_r_10a_10_r_485$' --output-on-failure
```

离线用例只用本进程创建的 PTY，不碰真实串口。最近一次结果：18 个用例、537 条检查、0 失败。

## 台架

```sh
cmake --build <build> --target bench_relay -j4
<build>/drivers/zs_di0_r_10a_10_r_485/tools/bench_relay --port <物理节点>
```

默认只读，退出零写；动作模式要同时给 `--action` 和 `--stop-policy-approved`。参数、退出停止与串口占用处理见 [tools/README.md](tools/README.md)。

## 已知边界

- `kProtocolVerified=false`：线圈地址 0..9 与“通道 n ＝ bit n-1”来自 KM2 派生资料，没有原厂页码，不得当作已核对事实。
- `SetRelayChannel` 不在框架的停止判据表里，实例挂上后会出现 `no_stop_predicate`，全局解除急停被保守阻塞。这是框架既定决定（线圈断开不等于机械已停），本型号不去消除它。
- 线圈回读只证明输出位状态，不证明触点未粘连、转子零速或毛刷已经停下。
- 掉总线后已吸合的继电器可能保持，板端无法通过断掉的线发 OFF；设备本地失联关断能力未核准，本轮不写任何看门狗寄存器。

协议来源、页码与未确认项统一登记在 [型号资料](../../../docs/硬件手册/ZS-DI0-R-10A-10-R-485/README.md)；接口契约见 [CONTRACT.md](CONTRACT.md)。
