# M6 B→C：G30 界面测试准备（2026-11-08）

状态：**仅完成本地准备，实机 UI 与真实 App 启动尚未执行。** 用户要求“测试先不用光纤”，因此路径 A 明确延期；既有 `g30_acceptance.py` 的以太网前置条件保持原样。B→C 是后续业务链路推进顺序；本工具的 `ui` / `launch` 是 G30 界面测试及真实 App 启动两个操作阶段，不把 App 启动称为路径 C 验收。

## 冻结输入与证据

入口：[g30_bc_acceptance.py](../../../tools/testing/g30_bc_acceptance.py)。配置、原始离线 DEX 输出、两个 dry-run 和完整本地测试输出在[bc-ui-preparation](证据/M6/bc-ui-preparation/)；[binding.json](证据/M6/bc-ui-preparation/binding.json) 将以下材料固定到同一份计划：

- 已安装/保留 main APK `2be970c783f4421f7866a35d67a0230f80e4568e3239cc63031f7ec7348ad7c8`，不部署当前 C6 构建。
- test APK `6610eea2bbcdadaa9d918dac18c1ed6d5fb53ecabd7bc5a7596225911a851eb1`，使用现有冻结文件，不重新构建。
- 原 UI 源码 SHA `212aabdef6e35f051d9e301c6746e304fdb890f1d7daf6145c2c47e1117d0c5d`；历史 test-entry-fix 记录显示只修改 formal 测试的显式 Unit 返回类型。
- 对**该冻结 test APK**运行本地 `apkanalyzer dex code`，实际读出 `ConsoleNavigationTest` 中三个 `public final ...()V` 且带 `org.junit.Test` 注解的方法；另存 `NoActions` 类的实际 DEX 输出。源码/历史记录仅作出处支持，不单独充当 APK 证明，也不声称编译可复现。
- 已有正式公开证明 SHA `7aee5cf0b3ceeb10680b2bacc4c0fda0bf60df53568e58ff9e187225cfa41a3f`，完整正式 key_id `0221f9798d83445e8e26f71c112641d6fc1ff35f14c04872866eade5084a76e9`；复核既有独立 24/24 结果，不重跑密钥探针。

site.json 精确绑定绝对 ADB 路径、既有 serial `192.168.0.199:1234`、六项设备属性（含大小写敏感的 `ro.boot.Board`）、shell UID 2000 / App UID 10140、两个单一安装 APK 路径/版本/SHA，以及已知策略 `no_backup/signing-policy.json` 的 SHA `3e4b699e50b4feb9bab72aebdc9119340d131d8756f2efa8dc222c8725af26a6`。runner、ADB 二进制、配置原始字节、UI 源码、出处/DEX/证明文件的 hash 均进入计划。

## 操作边界

默认运行只读本地输入并输出计划；不调用 subprocess / ADB，不建立网络连接，也不创建执行证据。可离线检查：

```sh
python3 -B tools/testing/g30_bc_acceptance.py --config docs/协作开发/主框架/证据/M6/bc-ui-preparation/site.json --stage ui
python3 -B tools/testing/g30_bc_acceptance.py --config docs/协作开发/主框架/证据/M6/bc-ui-preparation/site.json --stage launch
```

执行必须由主会话先审查并明确放行**对应阶段的完整 plan SHA**，再使用 `--apply --approved-plan-sha256 <对应SHA>`。准备时冻结的 UI plan 为 `cb4bd2528ad4b81d79e7c82daf1226fee60e98c8bd3724976218509168721d07`；launch plan 为 `936a554e7d44d48803fdac5055691ea4b87e2a4e16b640a886f068ae1323afe9`。这些 hash 是待审计划，不表示授权已取得；源码或配置变化后必须重新生成、审查。

每次远端调用先被动读取本机 `/proc/net/tcp` 确认已有 `127.0.0.1:5037` listener；所有 argv 固定显式 `-H 127.0.0.1 -P 5037 -s 192.168.0.199:1234`。不启动/重启/连接 ADB，不提权。每次 mutation 前重新核对完整身份、shell/App UID、APK 单路径/版本/SHA，以及已知策略的 `stat -c %u:%a:%F` = `10140:600:regular file` 和 SHA；本地源/配置/证明也再次比对。只读取指定策略的 metadata/hash，不读取内容或其他私有文件。

`ui` 首先记录 `wm size` / `wm density` / `wm user-rotation`；后者是旋转策略，不冒充即时传感器方向。既有 App 进程必须不存在。执行期间用户不要启动真实 App 或输入密码。只调用一次 `com.km3.console.ui.ConsoleNavigationTest`，不传硬件 opt-in；要求明确 `OK (3 tests)` 和唯一 `INSTRUMENTATION_CODE: -1` 且无失败标记。测试的状态、设备、控制、未知结果、设置、公开指纹、诊断、登录等画面使用 fixture/NoActions，控制/急停动作只更新测试内存。测试内 `UiAutomation.takeScreenshot()` 是物理显示截图，因此真实运行前必须确认屏幕无个人隐私或外部覆盖画面。

只有上述测试成功，才拉取公共 `m4-ui` 文件夹内八个固定 PNG；不抓其他界面或目录。检查 PNG 结构/CRC/尺寸/压缩数据并记录 hash，尺寸应匹配 wm 当前配置的横/竖方向之一。自由旋转策略不证明截图瞬间的真实方向。无周期截图、后台轮询或 logcat/UI dump。

`launch` 必须先接受同一输入/源码/证明下的 UI 成功回执，并复核其命令和八张 PNG 的 hash。再完整重验远端 guard，仅调用一次 `am start -n com.km3.console/.MainActivity`。之后停止全部抓屏/拉图/界面探测，人工登录与完整正式指纹核对仍待进行。启动 `Repository.initialize` 会读取既有正式身份并进行随机签名自检，可能触碰正式私钥；不能称为“私钥完全未触碰”。预期不递增命令序号，但本阶段不读取/修改计数器，不把预期写成测量事实。

不清数据、不保存设置、不修改密钥/计数器/策略/信任，不输入账户密码或处理票据，不发送硬件控制，不做光纤请求/抓包，不部署 APK。

## 一次性与失败保留

每阶段先创建固定 evidence 根下的一次性 claim，再写原始命令回执及 hash。目录 0700、回执/PNG 0600。mutation 发送前持久保存 pending；仅正常返回并保存原始回执后清除此 pending。超时、打断、磁盘写入失败保留未知状态，不自动重试、不 force-stop、不清理远端、不声称远端已完成。即便正常返回但 JUnit 不满足要求，阶段也已消耗，只保留失败证据；不得换目录绕过一次性约束。主会话必须审查任何新计划或后续恢复。

## 本地验证与未验证项

`python3 -B -m unittest discover -s tools/tests -p test_g30_bc_acceptance.py -v`：**rc 0，16 个测试方法全部通过**。覆盖默认零 subprocess/设备访问/证据写入、错误审批 hash、身份/APK/UID/策略漂移、旧证明异常、源/配置/证明临发前漂移、单次执行、JUnit3 失败/超时/中断、回执写入失败、launch 前置回执/图片完整性及启动后不再抓屏。完整原始输出见 [local-validation.json](证据/M6/bc-ui-preparation/local-validation.json)。最初本地测试两个错误的 mock/断言已修正，失败及重跑记录见 [validation-history.json](证据/M6/bc-ui-preparation/validation-history.json)。

两个默认 dry-run 均 rc 0；其调用的 runner 未访问设备。离线 DEX 提取两次均 rc 0。未进行任何 ADB/SSH/网络/安装/Android rebuild 或实机 UI 操作。FakeADB 通过不代表真实 G30 界面、真实 B/C 链路、业务交互、登录或人工指纹验收通过。实机调用仍等待主会话逐阶段放行。
