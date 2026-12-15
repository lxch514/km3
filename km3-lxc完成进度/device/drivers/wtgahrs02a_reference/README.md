# wtgahrs02a_reference

阻塞：来源实体SINDT-485，仅声称WTGAHRS02A-compatible；SDK溯源/许可未齐。

实现：[driver/wtgahrs02a_reference_driver.hpp](driver/wtgahrs02a_reference_driver.hpp)；来源：[硬件资料](../../../docs/硬件手册/WTGAHRS02A/README.md)。全新适配冻结 IDriver 四入口，不复制 km2-x 的串口/全局状态实现。

`Submit`/`RequestStop` 均 ECommandRejected；`PollResult` 无事件为 ENotFound。静态 Registration / registration.json 保留于独立离线目录，`runtime_enabled:false` 不传给运行时 Host；`software_only:true` 保持物理总线隔离语义；Create 恒 EInvalidConfig，不构造假读数。零 Operation 不是生产能力，仍需冻结只读能力表达。

## 显式类型配置

无HAL/端口/slave；DecodeAttitude(already_validated_words, AttitudeConfig{angle_deg,temperature_c})。调用者必须先独立确认候选word布局。

[inert-config.example.json](inert-config.example.json) 是说明性占位，不是 device.json 或可解析生产配置。不得将 null 替换为源项目现场值。没有 SampleOnce/HAL/端口绑定，只有独立离线换算或语义函数。

## 字段与完成语义

DriverSnapshot=Unsupported/sample_seq=0；纯函数 Attitude 中 angle_deg[3] 与 temperature_c，不能把姿态写入 PositionMm/Percent；未提供采样工厂。

`completion_basis` 的合同依据见 CONTRACT.md；没有采样 Operation，不伪造 Confirmed 事件。

## 离线测试

集成后：`cmake --build <host-build> --target test_wtgahrs02a_reference`；`ctest --test-dir <host-build> -R '^wtgahrs02a_reference$' -V`。定向外部驱动测试工程和原始输出在 `/home/zakiu/km3-artifacts/M10/sensors/`，宿主测试只访问临时PTY。

维护限制与缺口：[CONTRACT.md](CONTRACT.md)。

## 显式比例配置

`angle_deg_per_count`, `temperature_c_per_count` 均无默认值，必须为正且finite；不根据源项目或端口自动选择。离线夹具显式填来源候选比例，并测试非默认比例和0/负数/NaN/Inf拒绝。协议编码常量（如SHT的负温偏移10000）仍作为unverified协议候选，与比例配置分开。
