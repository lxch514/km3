# TS5009 兼容入口

当前统一程序是 `tools/lift_bench/run.sh`。本目录保留 TS ABI adapter；
`run.sh` 与 `python3 -m ts5009_bench` 兼容转交统一三型号界面并默认选择 TS5009。
不再发布独立 TS TUI。旧顶层 TS 配置仍可交给兼容入口，由前端包装为统一配置的 `ts5009` 对象。

```sh
tools/ts5009_bench/run.sh --once
tools/lift_bench/run.sh --models ts5009 --readonly --once --json --config /path/to/reviewed-unified.json
tools/lift_bench/run.sh --mock --once
```

统一操作：上下/Tab选台，`f/b`正反点动，`r/p`输入相对/绝对输出轴角度后Enter一次执行，
`a`步长、`s`输出轴度/s，大写`B`抱闸，空格全停，`x`当前台/组停止，`q`退出。
TS组按成员顺序逐台完成；失败或停止取消余下成员，不承诺同步。
未配置不打开TS；TS-only不加载AB库、不做USB预检、发现或P65失能采集。

Python不编码帧、不换算电机单位。TS独立DSO保留ABI1原8导出，增加marker1及
`validate_output_motion`/`move_output`，完整生产导出恰好11个；旧库缺扩展时拒绝统一控制。
绝对目标由C++在同一次新鲜安全读取后计算，仍受原单次/累计预算、方向、减速比、
量化、软限与速度约束。快照目标和起点是原生输出轴度；配置值不自动升级为现场核实。

只读退出零控制写。控制退出尝试停止并恢复最初可信抱闸，不自动回起点；
失败/Unknown保留，未知动作不自动重发。抱闸许可必须来自明确审核配置和现场契约，
程序不自动开启许可、上电、清错、写PID/加速度、设零或发送0x80清圈关闭。
启动及常规完整刷新保留六项状态读取，Safety四读；PID30、加速度33、扭矩37不自动读写。

全部TS ABI操作由专用创建线程串行执行；已进入的同步读取无法被键盘中断。
默认每笔200ms时Safety仅接收等待预算可达800ms，Full可达1200ms，另有发送/日志/调度开销，
软件停止不是硬急停。协议/安全细节见 [原生说明](../../device/tools/ts5009_bench/README.md)，
统一交互与持久设置见 [统一工具说明](../lift_bench/README.md)。

唯一新发布包为 `lift-bench-<SOURCE12>`，含两个独立DSO与完整Python前端；
旧已安装 `ts5009-bench` 稳定链接和目录保留，迁移不覆盖它。
