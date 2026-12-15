# 选设备后空登录页：导航修复 001

源码中确认存在导航图随能力变化而重置的缺陷；已做最小 UI 修复。主会话独立确认“空登录页 + 设备/状态/控制/设置芯片仍存在 + 所选设备名/ID仍存在 + 无会话失效提示”，与该缺陷路径吻合。完整 Compose 时序尚未运行公开仪器 fixture，因此不把字节码推导冒充真机运行证据，不将此现象描述成服务端凭据/会话过期。

## 因果与边界

修前 `ConsoleApp` 仅注册 supported 模块，首次有效状态含 `thruster.set_output` 时新增输出演示 route。Navigation 2.7.7 的 `NavGraph.equals` 检查子节点数，不同 graph 的 `NavController.setGraph` 清旧图并从 `login` 起点进入。纠偏 effect 不以 current route 为 key，可能留下有效 session 对应的空登录页。已保存本机依赖的精确字节码：`NavHost.javap.txt`、`NavGraph.javap.txt`、`NavController-setGraph.javap.txt`。修前源码 SHA 和根路径见 `source-before.json`。

前端架构 §4/§5 要求按角色隐藏受限操作、服务端鉴权以及 401/4001 才按会话失效处理；没有必须动态删除 destination 的硬约束。`M4-ui.md:25` 描述旧动态注册实现，属于历史报告，主会话需在后续台账记录此次修正。

## 改动

- `android/app/src/main/java/com/km3/console/ui/ConsoleApp.kt`：稳定注册所有已安装模块的 route。芯片继续只显示 supported。`rememberUpdatedState` 让 retained destination 实时读取会话、设备选择及当前 allowed routes；不满足条件不调用 `module.Content()`。保留能力失去时转状态页的 effect。没有简单加入 current key，以免选中设备者无法返回设备列表。
- `android/app/src/androidTest/java/com/km3/console/ui/ConsoleNavigationTest.kt`：新增首次设备选择 → 状态页 → 首帧能力出现仍保持状态页、登录输入不出现、已选设备可回列表再进入的公开 fixture；扩展能力撤销/恢复和会话撤销场景，模块 Content 自身断言当前会话/选择/能力有效，确保即便 redirect effect 前发生未授权渲染也失败。
- `ServerLink.kt`、`DefaultConsoleRepository.kt`、`LocalStore.kt` SHA 均未变，见 `auth-source-unchanged.json`。不改认证、命令/签名/guard、公钥、C6、工具、服务器或原证据。

`ConsoleApp.patch` 为精确生产改动 diff，修前内容反向重建后 SHA 与修前实采值一致。

## 实际验证

`build-001.command.json` 保存完整 argv、环境、UTC、cwd 与 rc，原始输出在 `build-001.stdout`。在独立冻结源码上以 JDK17、`--offline --no-daemon --max-workers=2` 执行：

```
:app:testDebugUnitTest
  --tests com.km3.console.link.ServerLinkTest
  --tests com.km3.console.data.SessionRestoreTest
  --tests com.km3.console.data.RepositoryTest
  --tests com.km3.console.data.LocalStoreTest
  --tests com.km3.console.ui.UiPolicyTest
  --tests com.km3.console.modules.ConsoleModuleTest
:app:assembleDebug
:app:assembleDebugAndroidTest
```

2026-11-08 10:28:11–10:28:50 UTC，rc=0，`BUILD SUCCESSFUL in 38s`，91 tasks / 53 executed / 38 from cache。6 suites 共44 tests，failures=0、errors=0、skipped=0；JUnit XML 原文与 `jvm-results.json` 已保存。`compileDebugAndroidTestKotlin` 真实执行并成功，主/测试 APK 已打包。构建警告原样保留，未发生失败重试。

导航仪器 **未执行**，没有 ADB、安装、模拟器/设备运行或网络。44 JVM 项是相关回归，不能替代新导航 instrumentation 的运行结果。

## 冻结产物与来源

独立目录 `/tmp/km3-postselect-nav-1lsbbbql` 保存完整源码快照、构建目录、`inputs.json`、`manifest.json` 及 `artifacts/`，所有旧候选保持不变。

- 主 APK：`artifacts/app-debug.apk`，20,065,121 bytes，SHA256 `63a89647ad58ac7203a059237228882f1f4a9fb264bf3c3880a8d59f6fd48cda`。
- 测试 APK：`artifacts/app-debug-androidTest.apk`，1,075,835 bytes，SHA256 `844c38e047f468a8e84e0f7cd4ef91089e32283d7a98e9f962e563a13db252e4`。

`inputs.json` 逐项列明77个源码、构建声明、proto、公共 test_vector 文件或符号链接。源文件仅来自本次工作树；构建使用本机现有 Android SDK/JDK17/Gradle及依赖缓存，不新增依赖、不更改版本声明；外部工具链/依赖缓存不是独立封存物。本次构建后77项快照输入0变化，当前工作树对快照0 drift。`manifest.json` 和 `inputs.json` 亦复制到本证据目录。`sha256sum -c SHA256SUMS` 实跑 rc=0，两项成功，见 `checksum.command.json`。

## 剩余验收与清理

待主会话独立 review、更新冻结 baseline/sourceguard，并在另行安排的公开仪器环境实际运行新增/扩展导航 fixture。真实 App 升级后保留有效会话与 Keystore、正式状态页恢复和 B/C 验收均未由本任务执行或宣称完成。

只新增本证据目录与 owned `/tmp/km3-postselect-nav-1lsbbbql` 快照/构建产物，均按交付要求保留。未启动持久进程，无远端文件/配置/服务变化；无清理事项。无 harness 访问、递归委派、commit/push、ADB/SSH/真实网络、实际账号/私有存储/密码/票据读取或设备动作。
