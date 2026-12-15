# ks114_v100 契约

范围：M10 wave2离线移植。阻塞：km2-x 只有 FD07-3/C18R；不是 KS114-V100。

## 当前阻塞

KS114-V100 原始通信手册、物理后缀/固件、串口与slave配置、距离标度与盲区、无回波/超量程编码、地址/波特率持久语义。

全部协议事实维持 unverified/cite:null；[protocol_facts.json](driver/protocol_facts.json)登记来源与hash。生产静态工厂恒 EInvalidConfig。`runtime_enabled:false` 将零 Operation 描述隔离至独立离线catalog，不传运行时Host；`software_only:true`仍保持物理总线隔离语义；本类不产生mock反馈。不得启用真实采样来绕过资料阻塞。

## 状态、时间与完成

生产 DriverSnapshot=Unsupported/sample_seq=0；Classify 仅把 Missing/NoEcho/OverRange/Distance 转成通用 validity，不写入生产测量。

有匹配字段且收到新鲜有效反馈时，传感器完成依据候选为 `feedback_reached`；SHT30温度、NVVV电流/温度/输出状态具备同义字段。JC-102压力和其余阻塞模型尚不能在冻结API内给出该完成证据，保持 Unsupported；未来字段冻结后重开该项。当前无传感器采样 Operation，所有命令拒绝、无票据、无Confirmed事件。

采样成功以主机单调接收完成时间标记 `sample_mono_us == received_mono_us`，typed diagnostics的 `sample_time_source=HostReceive`；来源没有已核验设备时钟。这样只能证明主机接收年龄，不能证明设备内部更新年龄。`max_age_ms`显式非零，精确阈值处有效、超出阈值 Stale，时间倒退 Fault。状态seq溢出拒绝新样本，不回绕。

尚无反馈为Missing；协议/换算失败为Fault（首次超时/离线为Missing）；保留last-good、时间与seq，撤销当前有效，不把未采到填成有效0。新合法样本才递增seq并恢复Valid。没有匹配冻结字段时 snapshot=Unsupported，而 typed diagnostics 可以独立Valid/Stale/Fault。共享状态源在 `device/include/km3/drivers/sensor_state.hpp`。

## IO与恢复

无HAL、无收发、无SDK调用。纯函数的成功不是物理采样，不能晋升生产Snapshot。

析构不发包、不改服务、不持久化；HAL由测试caller拥有。无自动后台周期、无硬件工具或现场端口探测。

## RT可达性

所有IDriver入口/诊断读取/采样均仅非RT owner串行调用。Modbus会分配、等待，因此没有函数获准进入RT。RT只能由上层复制经审查的定长快照；本轮不接RT管线。

## 扩展候选

PositionMm 可以表达距离但需冻结距离参考面、方向与回波质量；如需 EchoState/RangeQuality 为新增候选，影响 SensorManager、RT测距保护和客户端。

## 验收边界

离线literal decode、PTY（适用时）与fail-closed测试只支持协议逻辑/宿主transport，不证明型号身份、物理精度、端口、真实共享总线时序、内部采样新鲜度。ASan/TSan/交叉编译以主集成报告原始输出为准；未执行项不得称通过。

## M11 API v2 兼容适配（2026-11-10）

静态注册引用 `kDriverApiVersion`，随共享接口升至 2；型号描述 JSON 字节保持不变。仅补充快照时间来源，不改变本轮已有测量投影、命令支持、生产工厂与资料阻塞。

当前仍无已采集样本，序号为 0，`timestamp_source=Unknown`、`capture_uncertainty_us=0`、`pressure_reference=Unknown`。新字段可表达压力、姿态或计数，不代表本型号已经获得采样入口或经过型号核验。
