# wtgahrs02a_reference 契约

范围：M10 wave2离线移植。阻塞：来源实体SINDT-485，仅声称WTGAHRS02A-compatible；SDK溯源/许可未齐。

## 当前阻塞

WTGAHRS02A实体铭牌/固件、原始手册与坐标/姿态约定；SDK固定官方来源/发布版本/许可证；是否有设备采样时钟。

全部协议事实维持 unverified/cite:null；[protocol_facts.json](driver/protocol_facts.json)登记来源与hash。生产静态工厂恒 EInvalidConfig。`runtime_enabled:false` 将零 Operation 描述隔离至独立离线catalog，不传运行时Host；`software_only:true`仍保持物理总线隔离语义；本类不产生mock反馈。不得启用真实采样来绕过资料阻塞。

## 状态、时间与完成

DriverSnapshot=Unsupported/sample_seq=0；纯函数 Attitude 中 angle_deg[3] 与 temperature_c，不能把姿态写入 PositionMm/Percent；未提供采样工厂。

有匹配字段且收到新鲜有效反馈时，传感器完成依据候选为 `feedback_reached`；SHT30温度、NVVV电流/温度/输出状态具备同义字段。JC-102压力和其余阻塞模型尚不能在冻结API内给出该完成证据，保持 Unsupported；未来字段冻结后重开该项。当前无传感器采样 Operation，所有命令拒绝、无票据、无Confirmed事件。

采样成功以主机单调接收完成时间标记 `sample_mono_us == received_mono_us`，typed diagnostics的 `sample_time_source=HostReceive`；来源没有已核验设备时钟。这样只能证明主机接收年龄，不能证明设备内部更新年龄。`max_age_ms`显式非零，精确阈值处有效、超出阈值 Stale，时间倒退 Fault。状态seq溢出拒绝新样本，不回绕。

尚无反馈为Missing；协议/换算失败为Fault（首次超时/离线为Missing）；保留last-good、时间与seq，撤销当前有效，不把未采到填成有效0。新合法样本才递增seq并恢复Valid。没有匹配冻结字段时 snapshot=Unsupported，而 typed diagnostics 可以独立Valid/Stale/Fault。共享状态源在 `device/include/km3/drivers/sensor_state.hpp`。

## IO与恢复

无HAL、无收发、无SDK调用。纯函数的成功不是物理采样，不能晋升生产Snapshot。

析构不发包、不改服务、不持久化；HAL由测试caller拥有。无自动后台周期、无硬件工具或现场端口探测。

## RT可达性

所有IDriver入口/诊断读取/采样均仅非RT owner串行调用。Modbus会分配、等待，因此没有函数获准进入RT。RT只能由上层复制经审查的定长快照；本轮不接RT管线。

## 扩展候选

候选 RollDeg/PitchDeg/YawDeg 与坐标系、安装变换、分轴有效性；影响 SensorManager、姿态融合/RT姿态保护、IPC/proto和客户端。TemperatureC 虽已有字段，但身份未核对时不开放采集。

## 验收边界

离线literal decode、PTY（适用时）与fail-closed测试只支持协议逻辑/宿主transport，不证明型号身份、物理精度、端口、真实共享总线时序、内部采样新鲜度。ASan/TSan/交叉编译以主集成报告原始输出为准；未执行项不得称通过。

## 显式比例配置

`angle_deg_per_count`, `temperature_c_per_count` 均无默认值，必须为正且finite；不根据源项目或端口自动选择。离线夹具显式填来源候选比例，并测试非默认比例和0/负数/NaN/Inf拒绝。协议编码常量（如SHT的负温偏移10000）仍作为unverified协议候选，与比例配置分开。

## M11 API v2 兼容适配（2026-11-10）

静态注册引用 `kDriverApiVersion`，随共享接口升至 2；型号描述 JSON 字节保持不变。仅补充快照时间来源，不改变本轮已有测量投影、命令支持、生产工厂与资料阻塞。

当前仍无已采集样本，序号为 0，`timestamp_source=Unknown`、`capture_uncertainty_us=0`、`pressure_reference=Unknown`。新字段可表达压力、姿态或计数，不代表本型号已经获得采样入口或经过型号核验。
