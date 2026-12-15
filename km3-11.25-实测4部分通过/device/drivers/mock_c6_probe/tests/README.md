本目录 `test_mock_c6_probe.cpp` 为本型号本地契约测试。
使用实际自动生成注册表与既有 DriverHost/RuntimePipeline/IPC，不连接物理设备。
包含加入/移除、37.25% 模拟反馈、禁止物理绑定与独有能力/新鲜样本的 IPC 发布。
复用现有 `device/tests/test_harness.hpp` 断言宏；不访问仓库根的受保护目录。
