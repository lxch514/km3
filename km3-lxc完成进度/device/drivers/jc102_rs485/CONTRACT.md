# jc102_rs485 契约

范围：M10 wave2离线移植。候选协议已实现离线采样；型号系列匹配，原厂页码与停止位冲突未消解。

## 当前阻塞

原厂 JC-102 具体后缀/硬件版本、压力基准、精度、额定范围、设备异常编码；原始通信表及停止位冲突回复。

全部协议事实维持 unverified/cite:null；[protocol_facts.json](driver/protocol_facts.json)登记来源与hash。生产静态工厂恒 EInvalidConfig。`runtime_enabled:false` 将零 Operation 描述隔离至独立离线catalog，不传运行时Host；`software_only:true`仍保持物理总线隔离语义；本类不产生mock反馈。不得启用真实采样来绕过资料阻塞。

## 状态、时间与完成

M10 初版无 Pressure 字段；本次 v2 兼容仍保留原有 DriverSnapshot 无 measured_fields、采样后 Unsupported 的投影；ReadDiagnostics 独立给出 raw_counts、pressure_kpa、reference、validity、sequence、received_mono_us、HostReceive。

有匹配字段且收到新鲜有效反馈时，传感器完成依据候选为 `feedback_reached`；SHT30温度、NVVV电流/温度/输出状态具备同义字段。JC-102 压力和其余阻塞模型尚未适配新的生产投影，保持 Unsupported；字段已由 M11 冻结，型号与投影仍需另行验收。当前无传感器采样 Operation，所有命令拒绝、无票据、无Confirmed事件。

采样成功以主机单调接收完成时间标记 `sample_mono_us == received_mono_us`，typed diagnostics的 `sample_time_source=HostReceive`；来源没有已核验设备时钟。这样只能证明主机接收年龄，不能证明设备内部更新年龄。`max_age_ms`显式非零，精确阈值处有效、超出阈值 Stale，时间倒退 Fault。状态seq溢出拒绝新样本，不回绕。

尚无反馈为Missing；协议/换算失败为Fault（首次超时/离线为Missing）；保留last-good、时间与seq，撤销当前有效，不把未采到填成有效0。新合法样本才递增seq并恢复Valid。没有匹配冻结字段时 snapshot=Unsupported，而 typed diagnostics 可以独立Valid/Stale/Fault。共享状态源在 `device/include/km3/drivers/sensor_state.hpp`。

## IO与恢复

生产 Driver 无采样或HAL入口。只读FC04及共享modbus::Client仅存在于测试专用 offline_session.hpp 的 OfflineSession 类；未定义 KM3_SENSOR_OFFLINE_TEST=1 时编译 #error，生产TU不包含该类，只有testtarget定义宏。构造不打开HAL，显式SampleOnce才事务。无CRC/timeout重试；Client/HAL在失配或超时后poison，禁止迟到帧满足下次请求。语义超量程不提交样本，后续合法帧可恢复。无写寄存器、配置、扫描或停止指令。

析构不发包、不改服务、不持久化；HAL由测试caller拥有。无自动后台周期、无硬件工具或现场端口探测。

## RT可达性

所有IDriver入口/诊断读取/采样均仅非RT owner串行调用。Modbus会分配、等待，因此没有函数获准进入RT。RT只能由上层复制经审查的定长快照；本轮不接RT管线。

## 扩展候选

候选 PressureKpa + PressureReference；影响 DriverSnapshot/ValidateSnapshot、SensorManager、RT 安全裁决、IPC/proto 及上位机遥测。压力基准与安全阈值必须由型号/机械负责人冻结。

## 验收边界

离线literal decode、PTY（适用时）与fail-closed测试只支持协议逻辑/宿主transport，不证明型号身份、物理精度、端口、真实共享总线时序、内部采样新鲜度。ASan/TSan/交叉编译以主集成报告原始输出为准；未执行项不得称通过。

## 复核后的隔离与原子性

生产头文件无 SampleOnce/HAL 构造器；测试编译门分别验证无宏、宏=0拒绝与宏=1允许。OfflineSession 在共享 Commit 接受新seq/时间/字段后才替换typed last_good；seq到UINT64_MAX时拒绝新帧并保留旧raw/读数/时间。对应真实PTY反例已加入。

## 显式比例配置

`kpa_per_count` 均无默认值，必须为正且finite；不根据源项目或端口自动选择。离线夹具显式填来源候选比例，并测试非默认比例和0/负数/NaN/Inf拒绝。协议编码常量（如SHT的负温偏移10000）仍作为unverified协议候选，与比例配置分开。

## M11 API v2 兼容适配（2026-11-10）

静态注册引用 `kDriverApiVersion`，随共享接口升至 2；型号描述 JSON 字节保持不变。仅补充快照时间来源，不改变本轮已有测量投影、命令支持、生产工厂与资料阻塞。

成功离线样本标记 `timestamp_source=HostReceive`、`capture_uncertainty_us=0`；保留原有主机单调采样时窗和 last-good 时间。现有快照未声明 Pressure 位，因此 `pressure_reference=Unknown`；JC-102 的显式压力基准继续留在 typed diagnostics。新字段的生产投影另行验收，不能由 API 升级自动启用。
