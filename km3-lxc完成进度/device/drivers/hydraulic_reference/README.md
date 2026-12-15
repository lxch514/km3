# hydraulic_reference

阻塞：清单未给完整型号；仅独立 signed decimal 换算参考。

实现：[driver/hydraulic_reference_driver.hpp](driver/hydraulic_reference_driver.hpp)；来源：[硬件资料](../../../docs/硬件手册/水压变送器/README.md)。全新适配冻结 IDriver 四入口，不复制 km2-x 的串口/全局状态实现。

`Submit`/`RequestStop` 均 ECommandRejected；`PollResult` 无事件为 ENotFound。静态 Registration / registration.json 保留于独立离线目录，`runtime_enabled:false` 不传给运行时 Host；`software_only:true` 保持物理总线隔离语义；Create 恒 EInvalidConfig，不构造假读数。零 Operation 不是生产能力，仍需冻结只读能力表达。

## 显式类型配置

无端口绑定；DecodeSignedDecimal(raw,decimals,ConversionConfig{unit(Kpa/Mpa), reference, range})。0..4为来源候选的小数位边界。

[inert-config.example.json](inert-config.example.json) 是说明性占位，不是 device.json 或可解析生产配置。不得将 null 替换为源项目现场值。没有 SampleOnce/HAL/端口绑定，只有独立离线换算或语义函数。

## 字段与完成语义

DriverSnapshot=Unsupported/sample_seq=0；换算 Result 不代表已采集压力，也不宣称单位代码适用于目标设备。

`completion_basis` 的合同依据见 CONTRACT.md；没有采样 Operation，不伪造 Confirmed 事件。

## 离线测试

集成后：`cmake --build <host-build> --target test_hydraulic_reference`；`ctest --test-dir <host-build> -R '^hydraulic_reference$' -V`。定向外部驱动测试工程和原始输出在 `/home/zakiu/km3-artifacts/M10/sensors/`，宿主测试只访问临时PTY。

维护限制与缺口：[CONTRACT.md](CONTRACT.md)。
