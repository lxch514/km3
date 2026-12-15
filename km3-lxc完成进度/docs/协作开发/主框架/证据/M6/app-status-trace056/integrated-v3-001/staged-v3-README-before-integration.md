# app-status-trace056 — combined v3，暂存未应用

集成候选为 `combined-v3.patch`：6 个生产 Kotlin 文件与 2 个正式 Android 单元测试文件。source78、已安装 APK 和远端状态没有变更。旧 v1/v2 patch、报告、日志不覆盖；`prior-v1/`、`prior-v2/` 保存对应暂存源和测试。仅主会话整合 GO 后才能应用与跑完整 Gradle。

v3 在 v2 基础上的变化只涉及三个文件：

- ConsoleViewModel.kt：追踪动作先在 busy guard 前检查权限，调度后重查，导出后再查；拒绝时清空 statusTraceText，给固定中文反馈，不再通过 throwing check 表示追踪拒绝。其他动作和策略未改。
- android/app/src/test/java/com/km3/console/link/DirectFrameSequenceTest.kt：6 项实际 DeviceLink 的帧序号/重连/回绕/签名/并发回归。
- android/app/src/test/java/com/km3/console/diagnostics/StatusTraceTest.kt：17 项纯追踪契约/边界/竞态/频率回归。

正式测试仅使用项目真实 API、JUnit、协程和测试内时钟/进程内流。没有把 tools 内的 Android/ViewModel/Repository 窄 API 夹具复制进 android/app/src/test。现有项目已依赖 JUnit4.13.2，应用这些文件后会进入正常 :app:testDebugUnitTest 发现范围；本轮未运行该 Gradle task。

产物：`staged/`、`combined-v3.patch`、`baseline-v3.json`、`delivery-manifest-v3.json`；`v2-to-v3-review-only.patch` 仅供增量审查。baseline-v3 固定原 5 个修改文件 SHA，并要求新 helper 和 2 个测试路径在真实源中不存在。

隔离复跑（分别检查 rc）：

```sh
python3 /home/zakiu/km3/tools/testing/app-status-trace056/tests/run_frame_v3.py --variant combined --include-existing-link-tests
python3 /home/zakiu/km3/tools/testing/app-status-trace056/tests/run_isolated_v3.py
python3 /home/zakiu/km3/tools/testing/app-status-trace056/tests/schema_check_v3.py
python3 /home/zakiu/km3/tools/testing/app-status-trace056/finalize_v3.py
# 以下预期 rc=1：旧 VM 对新的拒绝清理/固定反馈回归失败，保留旧版差异证据。
python3 /home/zakiu/km3/tools/testing/app-status-trace056/tests/run_isolated_v3.py --prior-v2-vm
```

前两条直接编译实际 staged/android/app/src/test 的新测试，而非工具目录副本；框架只在 owned 输出中使用现有 Kotlin/protobuf/JUnit/SDK 缓存，不调用 Gradle，不写原 app/build。VM 额外守卫测试仍在 tools，明确使用窄 API 夹具，不冒充 Android runtime。输出和输入 pins 在 test-output/v3/，证据副本在 docs 的 v3/ 下。

v2 发送修复保持原样：原 writeLock 内给帧头和外层 Message.seq_num 同时赋相同 16-bit 序号，不改内层签名/canonical/Command.command_seq/Heartbeat.sequence。来源是现有 Core 接收实现合同，不能冒充 F1 明文，也不能仅靠源码测试确认现场根因。

追踪仍是 64 报告/16 连接事件/8 boot 高水位、同键多候选不猜测且计 attribution_ambiguous_stage_dropped、锁内有界不可变快照/锁外 JSON；不声称零 observer 开销。只计 A，Compose SideEffect 不是显示帧。只在隐藏 DEBUG/admin 开关下由显式动作内联显示，无分享/剪贴板/logcat/文件/网络导出。

测量容差没有变化，继续使用 `测量判据-预声明-v2.md`。完整 Android/Hilt/Compose/Gradle、真实 UI 提取、Release 检查、APK 安装与现场验收均待主会话整合后完成。旧 054 仍 CLOSED，APK/源码变化后需新 scope/new bindings。

报告：`/home/zakiu/km3/docs/协作开发/主框架/证据/M6/app-status-trace056/combined-v3-暂存交付报告.md`。
