# ks114_v100

阻塞：km2-x 只有 FD07-3/C18R；不是 KS114-V100。

实现：[driver/ks114_v100_driver.hpp](driver/ks114_v100_driver.hpp)；来源：[硬件资料](../../../docs/硬件手册/KS114-V100/README.md)。全新适配冻结 IDriver 四入口，不复制 km2-x 的串口/全局状态实现。

`Submit`/`RequestStop` 均 ECommandRejected；`PollResult` 无事件为 ENotFound。静态 Registration / registration.json 保留于独立离线目录，`runtime_enabled:false` 不传给运行时 Host；`software_only:true` 保持物理总线隔离语义；Create 恒 EInvalidConfig，不构造假读数。零 Operation 不是生产能力，仍需冻结只读能力表达。

## 显式类型配置

只有通用 Identity；Classify 的 Range 为调用方显式离线区间。没有端口/站号/KS114寄存器/量程默认值。

[inert-config.example.json](inert-config.example.json) 是说明性占位，不是 device.json 或可解析生产配置。不得将 null 替换为源项目现场值。没有 SampleOnce/HAL/端口绑定，只有独立离线换算或语义函数。

## 字段与完成语义

生产 DriverSnapshot=Unsupported/sample_seq=0；Classify 仅把 Missing/NoEcho/OverRange/Distance 转成通用 validity，不写入生产测量。

`completion_basis` 的合同依据见 CONTRACT.md；没有采样 Operation，不伪造 Confirmed 事件。

## 离线测试

集成后：`cmake --build <host-build> --target test_ks114_v100`；`ctest --test-dir <host-build> -R '^ks114_v100$' -V`。定向外部驱动测试工程和原始输出在 `/home/zakiu/km3-artifacts/M10/sensors/`，宿主测试只访问临时PTY。

维护限制与缺口：[CONTRACT.md](CONTRACT.md)。
