# M2 旧硬件模板 M1 API 适配

保留原 CANopen 类、构造和方法，以及原测试断言。驱动继承 M1 IDriver；Submit/RequestStop 无条件 ECommandRejected，ticket 为零，不改变业务状态或发帧；PollResult 返回 ENotFound；显式配置的 instance_id 不从 node_id 推导，未知实例返回 ENotFound，已配置但无样本返回 EInvalidConfig 且不写输出。析构不发帧。此为软件拒绝骨架，不是协议实现或可运行的硬件驱动；原 SendMotion 等旧方法及其 OD 守卫未改变。新 API 由非 RT owner 串行调用，后续需针对具体型号完成协议、反馈、停止策略和验证。

## 验证

`python3 docs/协作开发/主框架/证据/M2/hardware-template/verify.py`（本次以相同脚本的 /tmp 路径调用，rc 0）在 /tmp 建立副本，按 new-driver.sh 的文本和文件名替换规则替换占位，调用现有 gen-od.py 生成 OD。生成器 rc 0，8 项均未核对；默认 g++ 编译 rc 1，日志确认来自 OD #error。仅该隔离测试副本定义现有 KM3_ALLOW_UNVERIFIED_OD=1，编译 rc 0，原测试与新增测试共 10 例、68 断言、0 失败，测试 rc 0；测试检查 ticket、状态、快照、空结果及析构前后零帧。生成 OD 输出直接修正了原模板生成头的占位命名空间，无需手改生成头。完整 argv、输出、rc 及源码和 fixture hash 见 verification.log。diff-check.log rc 0。

初次复制包含 Python 字节码造成解码失败，见 initial-fixture-failure.log；第二次测试链接缺少 clock.cpp，见 link-failure.log；已在最终脚本按生成器规则排除字节码并补齐时钟依赖。没有定义生产目标旁路宏，没有修改 OD、CMake、实际硬件驱动或 new-driver 流程，没有远端、设备或物理帧验证；CMake 集成由独立 owner 负责。
