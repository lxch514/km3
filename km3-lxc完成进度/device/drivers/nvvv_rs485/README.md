# nvvv_rs485

NVVV-RS485 候选只读采样完成；厂家版本与共享串口校验冲突未消解。

实现：[driver/nvvv_rs485_driver.hpp](driver/nvvv_rs485_driver.hpp)；来源：[硬件资料](../../../docs/硬件手册/NVVV-RS485/README.md)。全新适配冻结 IDriver 四入口，不复制 km2-x 的串口/全局状态实现。

`Submit`/`RequestStop` 均 ECommandRejected；`PollResult` 无事件为 ENotFound。静态 Registration / registration.json 保留于独立离线目录，`runtime_enabled:false` 不传给运行时 Host；`software_only:true` 保持物理总线隔离语义；Create 恒 EInvalidConfig，不构造假读数。零 Operation 不是生产能力，仍需冻结只读能力表达。

## 显式类型配置

identity, serial(全部六项), slave, voltage_v/current_a/power_w/temperature_c 各自(minimum,maximum), minimum_interval_ms(至少50)

[inert-config.example.json](inert-config.example.json) 是说明性占位，不是 device.json 或可解析生产配置。不得将 null 替换为源项目现场值。生产 Driver 只有拒绝式 IDriver 与纯 Decode，不含 HAL 构造器或 SampleOnce。测试专用 `driver/offline_session.hpp` 中的独立类 `OfflineSession` 才提供采样；该头文件要求 `KM3_SENSOR_OFFLINE_TEST=1`，宏未定义或值为0均 #error，仅 test目标定义此宏。生产TU不包含该类，避免条件宏改变类定义的ODR问题。测试显式注入已打开PTY；构造、ReadSnapshot、析构均不发帧、不打开端口。

## 字段与完成语义

CurrentA、TemperatureC、Enabled 仅承载实际同义读数；voltage_v、power_w、output_mode 和十个 raw words 留在专用 Diagnostics。

`completion_basis` 的合同依据见 CONTRACT.md；没有采样 Operation，不伪造 Confirmed 事件。

## 离线测试

集成后：`cmake --build <host-build> --target test_nvvv_rs485`；`ctest --test-dir <host-build> -R '^nvvv_rs485$' -V`。定向外部驱动测试工程和原始输出在 `/home/zakiu/km3-artifacts/M10/sensors/`，宿主测试只访问临时PTY。

维护限制与缺口：[CONTRACT.md](CONTRACT.md)。

## 复核后的隔离与原子性

生产头文件无 SampleOnce/HAL 构造器；测试编译门分别验证无宏、宏=0拒绝与宏=1允许。OfflineSession 在共享 Commit 接受新seq/时间/字段后才替换typed last_good；seq到UINT64_MAX时拒绝新帧并保留旧raw/读数/时间。对应真实PTY反例已加入。

## 显式比例配置

`voltage_v_per_count`, `current_a_per_count`, `power_w_per_count`, `temperature_c_per_count` 均无默认值，必须为正且finite；不根据源项目或端口自动选择。离线夹具显式填来源候选比例，并测试非默认比例和0/负数/NaN/Inf拒绝。协议编码常量（如SHT的负温偏移10000）仍作为unverified协议候选，与比例配置分开。
