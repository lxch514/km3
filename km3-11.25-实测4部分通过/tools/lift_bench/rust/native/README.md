# 原生 ABI 适配

`src/native/ffi.rs` 为冻结 C 头文件的已生成绑定；`layout.rs` 对全部 35 个 POD 的尺寸和每个字段偏移执行编译期断言。`layout_oracle.cpp` 使用真实 C++ 头文件重新输出这些断言。Cargo 只需要 Rust，不运行 Python、bindgen、clang 或 C++；源码树存在 C 头文件时，build.rs 检查固定指纹，头文件变化必须重新生成并审查绑定。

适配器在创建发现或控制句柄前解析全部符号并检查所有可调用版本标记。旧 ABI 的诊断/运动等缓存没有版本查询函数；调用始终初始化其既定 size/abi_version，由原生严格校验。所有原生 mutator 返回码保留，0 只代表受理；action_result 的 completion 必须比提交前的基线更新才属于本次操作。多机 execution、零点操作和节点 ID 操作保留完整原生字段。

真实发现持有通信 owner，唯一 donor 交接给控制句柄，不关闭重开。模拟发现沿既有 Python 路径使用原生 auto-FD 扫描，等 COMPLETE/resources_closed 后明确销毁仅支持扫描的 DiscoveryMock，再创建普通 C++ 控制 mock；不会把该扫描器冒充完整设备模型。mock 与 real donor 禁止混用。

所有句柄包含 Rc，因此不能跨线程移动或共享。引擎线程创建并持有原生资源；显式 close 或 release_unknown 返回0后才可 destroy。Drop 不发送命令、不阻塞、不隐式销毁仍活动的 owner，未释放时保留动态库映射。异常退出仍需引擎负责处理，不可把泄漏视为正常退出。

本目录的测试可用环境变量 KM3_TEST_NATIVE_LIBRARY 指向实际本机 C++ mock 库，覆盖发现、单/多机配置、真实缓存、使能、mm/s目标审阅执行、停止、显式失能和资源关闭。KM3_TEST_MISSING_LIBRARY / KM3_TEST_VERSION_LIBRARY 用于验证缺符号/错版本在 factory 前拒绝。没有提供这些库时对应测试明确跳过；离线检查不构成硬件验收。
