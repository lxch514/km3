# app-status-trace056 combined v3：正式测试与权限拒绝收口

本轮仅更新指定暂存/证据目录，未 apply、未改 source78、未配置或构建真实 Android 工程、未安装 APK、未进行网络/SSH/ADB/硬件操作。v2 的发送帧序号、歧义丢弃、不可变快照与锁外格式化保持不变；v3 只修改追踪动作的权限拒绝路径，并将回归加入正式单元测试源集。

## 精确交付

- `/home/zakiu/km3/tools/testing/app-status-trace056/combined-v3.patch`：SHA256 `481637002c013e5396cac13a84382ba91916f1c6290676cafd41d3de07e007cb`，55281 bytes。
- `/home/zakiu/km3/tools/testing/app-status-trace056/baseline-v3.json`：SHA256 `7890c27be64b36c15305a75f85b0b440121e6afd6622dc2cc97d84b5422e32ed`。
- 完整逐文件 pins：`delivery-manifest-v3.json`；增量审查：`/home/zakiu/km3/tools/testing/app-status-trace056/v2-to-v3-review-only.patch`。
- 总计 8 个暂存文件：6 个生产文件、2 个正式 Android 单元测试文件；相对 v2 的变化仅 ConsoleViewModel.kt 和两个新增测试。
- 既有 5 个修改文件的 source78 SHA 固定在 baseline-v3；新增 StatusTrace.kt、DirectFrameSequenceTest.kt、StatusTraceTest.kt 明确要求真实源路径不存在。全 78 个权威输入再次逐条检查一致，见 `source78-recheck-v3.json`。权威清单 SHA256 仍为 `270f4f8eedb33fe6f0867f356866fc9670cd4b9556b0820216fc1e97d4ab7320`。
- 旧 v2 patch SHA256 仍为 `4e5a8cca88aca4d37787a57bd152e46d6f4dc88ff11a18fcf5713e6c4339a1b3`，旧 v1 仍为 `ec953c30873ec6eb9cef1ff528142a06efbe59d2a016fa5d9efa17de2e8ea21b`。没有覆盖旧产物/证据；`prior-v2/` 另存 v2 暂存源与测试。

## 正式 Gradle 单元测试

新增路径：

1. `android/app/src/test/java/com/km3/console/link/DirectFrameSequenceTest.kt`：6 项，覆盖第二心跳、显式重连、自动重连、65535→0、普通命令/ESTOP 签名与 canonical/command_seq 保持、并发写序号原子性。
2. `android/app/src/test/java/com/km3/console/diagnostics/StatusTraceTest.kt`：17 项纯 Kotlin 契约、容量、窗口频率、RT 序号来源、归属歧义、跨 generation 竞态、异常隔离、并发与计数饱和测试。

正式文件只依赖真实生产 API、项目已存在的 JUnit4/协程，以及测试内进程内流/fake clock。不存在窄 Android/ViewModel/Repository API 夹具。Kotlin internal 测试访问方式沿用现有 DeviceLinkTest；项目已有 testImplementation junit:4.13.2。应用后这两份文件进入正常 `:app:testDebugUnitTest` 源集和 JUnit4 发现范围。

本轮隔离编译器实际读取的是这两份 staged/android/app/src/test 源文件，非 tools 里的旧副本。正式发帧测试相对 v2 证据只改了类名/注释，断言和流夹具完全相同；正式纯 helper 测试与 v2 测试字节相同，见 `v3/formal-test-promotion.log`。

**尚未执行完整 Gradle task**。以上是实际文件的隔离 Kotlin/JVM 编译与执行证据，不是 Android/Hilt/Compose 集成完成证明；等待主会话整合 GO 及升级入口/旧产物准备完成后统一构建。

## 追踪权限拒绝

begin/end/export 统一经 traceRun：

- 在普通 busy guard 前检查 DEBUG + debugEnabled + 当前 admin/superadmin，会话/角色失效时直接拒绝，清空旧 statusTraceText，并显示固定中文“当前无权使用状态观测，请检查登录、管理员权限及诊断开关”。
- 协程调度后再次检查，防止等待期间失权。
- export 读取后再次检查，失权不把读取结果放入 UI，并清空先前显示的 JSON。
- 进入采集前的授权检查失败不调用 begin/end/publicJson；不再用 throwing check 表达本追踪的拒绝。其他既有 UI 动作及安全策略未改。

额外 VM 测试仍只在 tools，使用明确标注的窄 API 夹具，未纳入正式 Android 测试源码。覆盖三重守卫矩阵、失权时 collector 窗口不变、已显示 JSON 被清理，以及真实 collector capture 锁等待期间会话被撤销后的后置检查：测试线程持有 process 监视器，让 export 到达 publicJson 并阻塞，再撤销 session 后释放，断言回调不抛异常、无 JSON、固定反馈、busy 最终清除。

旧 v2 在本隔离环境中的 check 异常由原 run 包装捕获，输出泛化失败反馈；最终红回归证明的是旧 JSON 未清理/反馈不准确，而非声称复现了一个未观察到的实际 UI 崩溃。

## 原始命令、退出码与限制

| 命令 | 结果 | 原始日志 |
| --- | --- | --- |
| `python3 /home/zakiu/km3/tools/testing/app-status-trace056/tests/run_frame_v3.py --variant combined --include-existing-link-tests` | script=0；javac=0，Kotlin=0，JUnit=0；OK (29 tests) | `v3/combined-regression/run.log` |
| `python3 /home/zakiu/km3/tools/testing/app-status-trace056/tests/run_isolated_v3.py` | script=0；Kotlin=0，JUnit=0；OK (21 tests) | `v3/trace/helper-tests.log` |
| `python3 /home/zakiu/km3/tools/testing/app-status-trace056/tests/run_isolated_v3.py --prior-v2-vm` | script=1；Kotlin=0，JUnit=1；21 项中 3 项固定反馈/旧 JSON 清理回归失败 | `v3/trace-prior-v2-vm-red/helper-tests.log` |
| `python3 /home/zakiu/km3/tools/testing/app-status-trace056/tests/schema_check_v3.py` | rc=0；2 个实际导出 JSON 严格 schema 白名单检查 | `v3/schema-check-v3.log` |
| `python3 /home/zakiu/km3/tools/testing/app-status-trace056/finalize_v3.py` | rc=0；78 输入不变、新路径不存在、8 暂存文件；内部 git apply --check=0，未 apply | `patch-check-v3.log` / `source78-recheck-v3.json` |

29 项 = 正式新发帧 6 项 + 原 FrameCodec 8 / LinkProtocol 11 / DeviceLink 4 项。21 项 = 正式新 helper 17 项 + 工具内 VM 4 项。两组共 50 项独立 JUnit 测试通过，不能外推全部工程测试或现场验收。

最终 red 使用冻结的 prior-v2 ConsoleViewModel、同一份最终 VM 回归测试和真实纯 helper。初版 VM 时序测试曾按 state 读取次数模拟撤销，发现它与新旧 guard 数量耦合，因此改成上述真实锁等待撤销；初版 red 输出保留为 `v3/trace-prior-v2-vm-red/helper-tests-run001.log`，不作为最终竞态证明。v3 没有降低正式断言，最终绿色输出和历史输出均保留。

生成 protobuf、Kotlin/JAR/SDK 来源沿用 v2 的本地缓存和既有 generated Km3.java；本轮仍仅写 owned 隔离编译目录，没有网络或 Android 网络服务调用。发帧全部为假 EthernetConnector + 进程内流，native Core 没有执行。

## 测量、集成和清理

测量方法与容差未改，继续使用 `测量判据-预声明-v2.md`，SHA256 `ca5e6f9aa7528896dbea4cef10a43f1427405eedb4f183105d8be2fa6ed2164a`。A/Repository/Compose 提交三个层次、稳定连接/boot、至少 30 样本、平均 950–1050ms、单次 500–1500ms、所有完整性计数为零等判据保持不变。B 未计量，Compose SideEffect 不是物理显示帧；observer 开销未测，不能声称零干扰。

本 worker 等待主会话定点审查后的整合 GO；不会自行 apply/build/install。完整 Gradle/Hilt/Compose、真实 UI JSON 可读性、Release 无采集与现场验收仍待执行。旧 054 保持 CLOSED，升级后需新 scope/new bindings，不再先跑有源码缺陷的旧 APK 命令验收。

清理：v3 隔离 classes/proto-classes 已移除；保留源、补丁、基线、真实测试、工具夹具、复跑脚本与红绿/历史日志。旧 v1/v2 证据未覆盖，未触及他人工作或 harness。
