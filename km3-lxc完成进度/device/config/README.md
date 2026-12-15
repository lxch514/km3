# 设备配置校验与 SYNC

`device.json` 是现场模板；`device.id` 的 REPLACE 必须在部署时替换。
校验使用生产 C++ 解析器和 `ValidateConfig`，避免另写一份宽松规则：

```sh
bash device/config/validate-config.sh "$PWD/build-host/km3-rt-controller" /path/device.json
```

此入口在创建线程、实时设置及打开设备之前退出；非零表示加载或校验失败。

驱动 API v2 的唯一冻结定义见
[v2 冻结文档](../../docs/协作开发/驱动接口冻结-v2-2026-11-10.md)。
`instances[].model_options` 是对象，解析为 `DriverInstance::model_options_json`
及三个独立类型化成员 `lift_options`、`pressure_options`、`relay_options`；
这些对象只在非实时边界使用，不进入 `RtParams`。
`model_options_json` 保存该对象的 JSON 文本（重序列化，保留键和值，不保留输入空白）。

非空对象必须且只能含下表中的一个段；段内拒绝未知键、缺项、错误类型及非有限数字。
省略 `model_options` 或给 `{}` 表示没有型号选项，不会补硬件参数。

| 段 | 必填键 | 规则 |
| --- | --- | --- |
| `lift` | `reduction_ratio`、`direction`，并至少给 `mm` / `deg` 中一组 | 减速比为有限正数，方向为整数 `1` 或 `-1`；每组必须完整声明 `range_min`、`range_max`、`tolerance` |
| `pressure` | `reference`、`scale`、`range_min`、`range_max` | 基准为 `gauge` / `absolute` / `differential`；标度为有限正数，范围以 Pa 表达 |
| `relay` | `channels` | 非空且不重复的 JSON 整数数组，元素为 `1..255`；可选 `brush_channel` 必须是其中一个通道 |

抬降 `mm` 是输出轴位移毫米，`deg` 是输出轴角度；各组限值和容差使用该组单位。
所有范围必须严格满足有限 `range_min < range_max`，范围宽度亦须有限；
抬降容差必须为有限正数且不超过对应范围宽度。减速比不提供毫米与角度之间的换算；
只配置 `mm` 不代表允许 `deg`，双单位实例必须各自配置范围与声明相应 operation。
例如以下选项同时明确两个单位，数值仅为离线示例，不是设备机械参数：

```json
{"lift":{"reduction_ratio":10,"direction":-1,
  "mm":{"range_min":0,"range_max":300,"tolerance":0.5},
  "deg":{"range_min":-180,"range_max":180,"tolerance":0.1}}}
```

继电器示例为 `{"relay":{"channels":[2,4],"brush_channel":4}}`。
`brush_channel` 只供 deprecated 命令 `brush.set_enabled` 映射到通用通道；
省略该键时兼容别名拒绝，不选择首个通道或猜默认值；通用命令为 `relay.set_channel`。
驱动 API 的 `uint16_t channel` 可以表达 `1..65535`，本配置与网络命令冻结为 `1..255`。

配置加载器负责结构、类型和数值校验，程序化配置也经过类型化数值校验；
Host 在创建任何 HAL 前，通过显式注册项的 `kind` 完成型号匹配：`lift` 必须给
抬降段、`pressure` 必须给压力段、`relay` 必须给继电器段，其余 kind 要求无型号选项。
这避免在公共配置解析器维护型号名称白名单；新增型号仍通过注册接入。
缺必需型号选项、类型与 kind 不符、无对应单位的能力声明均返回 `EInvalidConfig`。
单独加载成功只证明结构有效，不替代 Host 的型号/能力校验。

`network.sync_period_us` 对应 `RtParams::sync_period_us`，缺省 4000 微秒，
与未来周期控制使用同一参数快照。明确写入时只接受 JSON 整数 `1..1000000`；
拒绝 null、布尔、字符串、小数、负数和溢出。1 秒上限用于限制主站调度参数范围，
防止单位错误，并非电机时序保证。合法数值不等于总线带宽可行；默认 4000 微秒
来自**旧 can-2 分配（8 个节点）**的带宽预算测算（实测基线.md §十）。硬件清单 V2 后
can-2 只剩 5 项、PMMP4010B×4 移到 usb-can-2，而 usb-can-2 目前没有 SYNC 发送路径，
因此该默认值未按新拓扑重新对账，不构成任何总线的周期保证；
1 微秒周期必然超过经典 CAN 的帧容量。

默认不打开 CAN、不发 SYNC。现场服务要显式添加 `--enable-sync` 才发帧；
本次没有修改或部署 systemd 服务。开启要求完整配置成功加载并通过校验，
并存在 `bus.can[]` 中唯一的 `logical=can-2, protocol=canopen` 端点。
物理接口只读取该端点 `iface`，位速率只读取 `bitrate`；程序核对 netlink 实际
速率，不重新配置接口。配置失败绝不回退为默认硬件发送。

SYNC 使用独立 SCHED_OTHER 线程，以 CLOCK_MONOTONIC 绝对期限推进，
预构造 COB-ID 0x080、DLC 0 的经典帧，每次最多一帧；发送失败计数并继续到下一个
未来周期，过期周期跳过，不突发补发。该线程独立于控制环及可能阻塞的日志边界。
实际调度策略和优先级在启动时核对并输出；累计成功/失败、连续失败、跳过周期和
最大迟到量通过原子统计交日志边界输出。统计是各字段近似快照，不保证跨字段一致。
日志阻塞不会阻塞发帧线程。

首次帧在工作线程完成调度校验后的一个周期；信号/限时结束或工作线程致命错误时
停止，join 后不再有帧。发送失败保留计数；不会自动重启控制器。`1007h=0` 时停发
不会自动产生 EMCY，当前心跳/看门狗也未启用，不能把停发作为安全停止。
所有电机对象保持原状：不写 1005h/1006h、PDO 类型、60C2h 或任何其他对象。
本实现仅供发帧能力验收；SCHED_OTHER 抖动尚未通过未来 CSP/运动时序验收。

`SocketCanDevice` 遵循 `IDevice` 单调用方独占约定，不内部加锁。
`Stats()` 的 tx/rx 是本对象应用计数，`LinkInfo()` 的错误/状态是内核接口累计值；
bus-off 总数取观察通知与内核累计值的最大值，避免重复相加。Close/Open 不清零对象
计数；接口销毁/重建后的累计值比较不提供新代际语义。`Stats`/`StatusOf` 的 netlink
读取允许等待至多 100ms，不能放入 SYNC 周期；该周期只非阻塞发送与有界收取错误通知。
`LastLinkError`/`LastSystemError` 暴露遥测与系统错误，错误帧不会伪装成业务帧。
`RecoverFromBusOff` 是显式 netlink CAN_RESTART（可能因权限不足失败），不会重开
socket、切换链路、重配速率或发送任何电机报文。

`network.sync_cob_id` 默认来自生成的 CiA 301 `COB_SYNC` 常量（128），允许配置
标准 11 位非零 ID，显式非整数、零或越界会拒绝。PDO 传输只提供标准层 API，
没有生产 CLI 启用开关；型号工厂仍受全局 OD 闸门约束，节点须来自已核对配置。
