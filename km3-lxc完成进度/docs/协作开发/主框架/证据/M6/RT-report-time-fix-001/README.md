# RT report time fix 001

这是独立公共 runtime 修复；C6 后续对比必须以此公共 revision 为基线。`RuntimePipeline::Impl::State()` 在读完全部 nested targets 后调用实际 `CLOCK_MONOTONIC`，同时设置聚合 `sample_mono_us` 和 `received_mono_us`。query、periodic publish 和 shutdown publish 使用同一实现。未取 target 时间的最大值，未改 target 时间/validity/max-age/boot/seq、驱动、IPC、App、core 或 server。调用点在已验证 `SCHED_OTHER` 的 `BoundaryLoop`，未向 FIFO 线程增加分配、IO 或锁。

`test_rt_pipeline.cpp` 新增独立采样 driver：每次 `ReadSnapshot` 保证跨过一个微秒 tick 再采样，三 target 中保留一个此前已有效的固定样本；检查 query 和 publish 边界、无命令时零反馈、boot/seq/max-age。另一用例保留未来、过期、缺失和零时间非法样本，实际 `IsSnapshotFresh` 均 false；真正未来时间仍晚于 report，report 本身不晚于真实当前时间。这是 C++ 驱动 freshness 契约验证，不冒充 App UI 测试。

先红后绿原 argv、退出码、stdout/stderr 均由 `*.command.json` 及对应输出保存：`red-corrected-ctest` rc8，1314 checks /4 failures（两个 query、两个 publish）；`green-ctest` rc0，指定7项 CTest 全通过。rt_pipeline 20用例/1314检查；core_security134（包括未来source拒绝和旧状态admission）；driver_api154；proto_contract301；bridge210；discipline12；C6 3用例/52检查，全部0失败。既有 shutdown 未交付 safety 的提示完整保留。

两份 ARM RT 从新隔离源码视图构建，`arm-*-configure` 和 `arm-*-build` 均 rc0。baseline103项与candidate108项的103个公共构建输入逐字节相同，只多原 C6 leaf 的5项输入；公共 CMake 挂点不变。39个共同编译单元中，driver_host 和自动生成 registry 仅多叶子 PUBLIC include 目录，其余参数相同；无其他参数差异。生成注册表2/3项，baseline无C6符号、candidate有。文件/ELF header均确认 AArch64；未运行ARM程序。

本地交接产物：`/tmp/km3-report-time-fix-y_yi3zhx/local-arm-pair`。该目录供主会话审核及后续008冻结，不覆盖006/007。精确源码视图分别在同级 `baseline-source` 和 `candidate-source`，对应清单在本证据目录及pair子目录。195项旧清单中只有runtime_pipeline.cpp变更，其余194项不变；测试文件原本不在195清单，前后SHA和patch单独绑定。完整来源见 `provenance.json`。

baseline使用root已恢复的原2mock现场配置；这里未生成/更改现场config。candidate原third-instance patch字节不变，SHA `9a60a22b96df5e70add174bce1f1703789d28f6476140443da5bb6b37f65ec8d`。patch的bus=m5-software，而源码示例config的bus=simulation，因此不能把示例config误认为现场部署配置。

旧ELF源头仅做限定核查：003/006 manifest里的runtime_pipeline、driver_host cpp/header和C6 cpp四项相同；原ARM depfile仍指可变工作区，provenance未记录immutable source copy。当前host向软件driver注入Tick时间，故不能把root已实测的旧ELF负5..7微秒事实直接宣称为当前SoftwareDriver源码的已证原因。新两份产物从记录SHA的精确源码视图重新构建，关闭后续来源链。

保留了三类开发失败：首次红测试错误地用Query返回后已继续推进的fixture.now作下界，修正为查询开始前真实时间后在生产未改时重红；首次post-build audit未规范化depfile里的`..`而KeyError；第二次audit把允许的C6 include传播也误列为意外，核对后仅允许该路径并通过。失败/重试未被抹除，未放宽报告边界、未来样本或既有守卫。

本轮无网络、SSH、ADB、硬件、服务、部署、commit或push；未读/遍历workspace的harness。新/tmp工作目录及产物保留交接，其余临时物或旧冻结物未清理。runtime model/effort/input usage未由运行时暴露，均unknown。
