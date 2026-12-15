# 已安装 A/B 原生能力保留记录

工作树：`/home/zakiu/km3-worktrees/ts5009-lift`。集成起点 `d26845a2c57860e6e225a2fd65858d32c92b6dbd`，已安装源码来源 `7f3f5a4f3953fd192be03451443823088c458e3c`，共同基点 `056c0e45cc97bdc4b9521067fb0a8e7bd51ba0f2`。

本记录只负责本目录清单内 12 个文件。开始时这些文件没有工作树修改，且从共同基点到集成起点没有差异。因此逐文件从已安装提交精确导入，没有覆盖本范围内的后续修复。`installed-source.patch` 保留集成起点到已安装源码的原始补丁；`installed-source-manifest.json` 记录每个文件的 Git blob、SHA256 和字节数。导入未改分支、提交、构建、部署或操作硬件；其他协作者的文件未改。

## 保留行为

- 旧工厂和生产默认保留 B 软件位置范围、主机扭矩预算及原生最终位置模式。仅独立 debug policy ABI1 工厂在创建时冻结显式调试例外，不持久化，A 不受影响。
- B 主机 Kp/Kd 调参用于后续帧；既有帧保持原字节。组调参保持每台电机自己的扭矩配置。协议编码范围、有限数、故障、新鲜度、取消、单在途、关闭和共同帧所有权规则保留。
- 增加独立 BMotionMode ABI1，保留单台/组原生与固定周期 HostStep 切换、速度和单帧最大步幅；切换只允许空闲/普通 HOLD 边界，旧票据失效，组校验先于任何成员修改。
- HostStep 从上次已准入参考推进，保留亚量化余量、Prepare/Cancel 回滚、HAL Unknown 不重试、Carry 不推进参考、有限参考耗时和到位观察预算。
- 保留本次最终参考第一次不可撤回准入时间 `final_reference_tx_us`；中间小步 ACK、重复最终 HOLD 和参考完成不冒充机械到位或独立精度验收。
- 新 ABI 只增补导出；原 NativePositionState 104 字节与 Diagnostics 120 字节契约未改。实际 ELF 导出与 POD 编译断言仍需构建阶段验收。

## 已执行静态检查

命令（工作树根目录）：

```sh
python3 docs/协作开发/主框架/证据/M37/UNIFIED-R1/ab-preservation/check_preservation.py
```

最终退出码 **0**。原始输出见 `static-check.log`：12/12 文件与已安装源码逐字节相同；31/31 既有 multi runtime C 导出定义名称保留；新增 6 个定义；150 个既有测试用例名称保留，另导入 17 个用例（driver 80、multi_p65 19、multi_runtime 68，共 167 个用例定义）；指定文件 `git diff --check` 退出 0。这些是源码静态检查，不是执行了 167 个测试。首次检查脚本因工作树根路径层级多一层而退出 1，修正后重跑；失败原因和影响见 `static-check-initial-failure.txt`。

## 交给构建所有者的必跑原生验证（本记录作者未执行）

在统一 lift-bench 构建树完成配置后执行：

```sh
cmake --build <build-dir> --target test_lift_p65_driver test_lift_multi_p65 test_lift_multi_runtime -j2
ctest --test-dir <build-dir> --output-on-failure -R '^lift_bench_(p65_driver|multi_p65|multi_runtime)$'
ctest --test-dir <build-dir> --output-on-failure
nm -D --defined-only <build-dir>/libkm3_lift_bench.so
```

应记录实际命令、退出码、每个测试二进制的断言/失败数。三个聚焦目标分别包含 80/19/68 个用例；实际注册与断言总数以执行输出为准。可沿用独立 build-dir 用 `-DKM3_BENCH_SANITIZER=address` 和 `thread` 配置后跑上述三个聚焦测试。TS 子目标的消毒器与统一构建由构建所有者负责。导出检查至少确认 6 个新增 C 符号与历史 ABI marker，原生测试中的大小/偏移断言同时覆盖 BMotionMode 104 字节、最终参考时间偏移96、原 NativePositionState104、Diagnostics120。

当前风险/待验：精确源码导入尚未构建或运行；统一 TS/CMake 与 Python 前端由其他协作者集成；已安装来源的历史测试/板端结果不能替代本工作树执行。本工作不证明真实运动、负载、抱闸或机械精度。
