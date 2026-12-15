# mock_c6_probe

C6 纯软件接入探针，独有能力 `c6_probe`，来源由 DriverHost 上报 `mock`。
复用已冻结的 `SetThrusterPercent` 操作，不新增公共协议或枚举。

本目录由 `tools/hwdriver/new-driver.sh mock_c6_probe --mock --apply` 生成。
静态 `registration.json` 由既有 CMake 自动发现；实例、总线、限值、确认依据和停止批准由配置提供。
仅绑定 `bus.mock` 软件端点，不接受物理 HAL，不创建硬件总线，不发送 CAN/NMT/SYNC。
没有厂家协议、寄存器或实物验证声明；`od.json` 刻意为空。

`feedback_reached` 只表示内存模拟值达到，不能解释为真实转动或硬件反馈。
没有实例时，注册表中存在此型号也不会产生目标能力。Android 用独有 kind 过滤模块。

测试目标 `test_mock_c6_probe` 验证实际生成注册表、实例加入/移除、模拟反馈、
物理工厂零调用及真实本地 IPC 状态。没有远程、Android 实机或物理设备验收。
详见 `docs/协作开发/主框架/M6-C6-接入证明准备.md`。
