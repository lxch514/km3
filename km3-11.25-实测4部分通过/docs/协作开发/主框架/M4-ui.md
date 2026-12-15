# M4 Android 界面、模块与构建集成

**2026-11-08 当前实现修正：模块导航图已改为稳定注册全集，导航可见性和Content继续按实时会话/设备/能力守卫；以下supported动态注册/移除描述属于当时实现。** 参见[首帧能力回跳诊断与修正](M6-G30-首帧能力导航修正.md)。

最终状态：UI 源按 `source-freeze-v4.json` 冻结；`interop-005` 完整调用 rc0，74项 JVM / 0失败 / 0跳过，真实本机 M3/PG16/TLS1.3 互通11项检查，三类 APK 与 lint 编译完成。Instrumentation 3项已编译、0项运行；实际视觉未验证，保留 M5 G30。

本报告只覆盖 Android UI、主题、导航、Hilt 应用装配、资源、Manifest、Gradle、Android CI job 与 UI 测试；Repository/安全/通道由各自 owner 交付。基于既有脏工作树继续，保留 M1 `ConsoleModule` 接口、选择器与5项测试、原帧与签名向量，不回退 M3 server CI job。他人源文件不纳入本子域修改清单。未提交、部署、sudo、连接真实 G30、发帧或读取/遍历 harness。

## 界面与操作

方案沿用既有 Material 3 与系统明暗主题，语义间距和48dp触控下限集中在 `ui/theme/Theme.kt`。所选设备是操作范围：设备名称、真实 ID、路径 A / B / 离线、新鲜/陈旧/离线/未知与状态接收年龄常驻页首；选中设备后固定急停入口。页面内容按横屏宽度切换单列滚动或控制/记录双栏，不假设 G30 的实际 wm/density。没有新增品牌、图片或根 DESIGN.md；草案、页面地图与流程约束见 [M4 界面方案](M4-界面方案.md)。

登录页接受用户输入的 HTTPS 服务地址和凭据，密码不进入 SavedState 或持久化；在线设备从账号授权列表选择后默认进入状态。状态保留来源有效性、时钟域、boot、精确序号、目标值与实测反馈；缺值显示未知，无有效标记的反馈不当作实测零值。

控制内容来自 `snapshot.targets` 的目标、规范命令名和动态范围。M4 只提供 `thruster.set_output` / `climb.set_velocity` 演示输入，不按型号、节点或 ID 猜目标。所有其他能力仍在通用列表出现；新增 mock 驱动/配置不需要为状态展示修改 UI/Repository。普通控制在身份自检未就绪、角色不允许、离线或状态非新鲜时禁用；急停有独立启动路径，不受普通操作 busy 或容量 UI 限制，没有额外人类确认步骤。

命令记录逐条渲染 `CommandRecord.timeline`，同一帧内 ACK 与 RESULT 也各有一行，按接收顺序编号。`write_ack` 标“写入已确认，设备动作未核实”；unknown 明确显示“结果未知，请确认设备状态”，不自动重发。反馈达到仍注明按上报来源，软件模拟不冒充物理确认。

设置保存服务器、直连主机/端口、命令/状态/连接/心跳超时，展示算法、公开指纹、硬件级别、签名自检与证明链数量。公钥和证书链只导出公开 JSON，不含密码、票据、私钥或计数器；不会清除或重置序号。站点普通配置保存在 DataStore，Bearer 的 Keystore AES-GCM 由 data/security owner 实现。真正设备授权仍须人工核对指纹并经 SSH 预置。

DEBUG 且管理员身份可在设置“关于”连续点击7次后进入独立诊断导航页，提供“签名但不发送”和公开 envelope 分享。可选“未预置测试密钥（禁止预置）”使用独立 TEE signer/计数器，不上传该身份，也不替换正式公开指纹。Release 不配置该 signer，不显示入口；无软件签名降级。

界面反馈采用 Material 原生按压、焦点、选择与进度条，无另加页面入场动画。操作失败保留现有输入与导航位置；没有成功 RESULT 时不制造业务成功。

## 模块与装配

`ExampleConsoleModule` 自己持有 `ConsoleRepository`，用 Hilt `@IntoSet` 注册中文“输出演示”，required capability=`thruster.set_output`，稳定 route=`module/output-example`。NavHost 实际遍历 `selectConsoleModules` 的结果注册与显示路由；能力丢失时移除目的地并返回状态。现有接口与 selector 原样保留。Instrumentation 的第二个叶模块 fixture 证明真实导航可消费新增注册，不将它声明为真 G30 模块接入验收；M6 在公共 API/Nav 源冻结后再做新增叶文件证明。

`ConsoleComposition` 是唯一应用装配点，绑定 DeviceLink、ServerLink、AES-GCM LocalStore、TEE signer、Room 命令历史与 Repository；其余组件不重复提供 DI bindings。Manifest 保留 landscape 和明文关闭，增加 Ethernet requestNetwork 所需 CHANGE_NETWORK_STATE。没有加入网络域名/IP 明文豁免。备份规则按[Android 官方备份文档](https://developer.android.com/identity/data/autobackup#xml-config-syntax)对当前 App 使用的五个 credential-protected 存储域设云备份与设备迁移排除，保持 allowBackup=false，避免恢复签名计数与会话。

Android CI 使用仓库内 `android/gradlew`、JDK17、SDK setup，并执行 JVM tests、debug APK、minified release APK 和 androidTest APK 编译；M3 server job 保留。`proguard-rules.pro` 补齐 protobuf-lite 元数据规则。Release 输出仍是未发布签名的 APK，不等于已可上架。

## 本机证据

原始命令、环境、rc、完整 stdout/stderr 与逐套 XML 在 [UI 证据目录](证据/M4/ui/)。所有 Gradle 调用串行且 `--max-workers=2`，没有 clean 或删除其他 owner 的构建目录。

| 轮次 | 实际任务 | 结果 |
| --- | --- | --- |
| `gradle-001` | `:app:testDebugUnitTest :app:assembleDebug :app:assembleRelease :app:assembleDebugAndroidTest` | rc0，50 tests / 0 failures，APK 3 项编译成功；当时源码仍在并行补充 |
| `gradle-002` | 同上 | rc0，58 tests / 0 failures，APK 3 项编译成功；其后有新回归，不计最终冻结验收 |
| `interop-001` | 真实 M3 fixture + 上述任务 + `:app:lintDebug` | rc1；73 tests / 0 failures / 0 skips，APK 编译完成；lint 3错误（API31 getter守卫、API27资源、CAMERA feature）已修，原完整失败保留 |
| `interop-002` | 同上 | rc1；74 tests / 1 failure，fake WS 短轮询 TimeoutError 误终止 worker，等待状态超时；无放宽超时，修正预期轮询异常处理；当时另有 link 时钟修改，不计冻结证据 |
| `interop-003` | 同上 | rc1；74 tests / 0 failures / 0 skips，真实互通3条命令各发送1次、TLS1.3与吊销均观察到；新增未使用 device_* 备份域被 AGP8.2 lint 拒绝 |
| `interop-004` | 同上 | rc0；74 tests 与11 fixture检查完成，但含局部 lint 忽略的候选已撤回，禁止作为最终发布源；快照/日志原样保留 |
| **`interop-005`** | **同上，最终5域备份规则，无新增 lint 忽略或 baseline** | **rc0；74 tests / 0 failures / 0 skips；11 fixture检查；debug、minified unsigned release、androidTest APK编译成功；lint 0 errors / 5 warnings；fixture cleanup complete** |

`UiPolicyTest` 7项覆盖新鲜度/角色/通道/身份门控、ESTOP独立入口、Unknown精确中文、write_ack语义、ACK/RESULT标签保留、十进制范围与HTTPS地址校验。Instrumentation 3项覆盖真实导航、同帧ACK/RESULT、多级能力路由消失、动态范围输入和陈旧态禁用/急停可用；编译证据不等于已经运行。

本机 API34 软件模拟器首启在180秒预算内始终 ADB offline，自有模拟器已由环境 owner 停止；按主会话决定不延长重试。Instrumentation 3项已编译但没有运行，实际视觉未验证，不用 Preview 或 HTML 代替，M5 应在真实 G30 上逐条执行并截图。当前没有实际 G30 视觉、TEE、以太网、A/B切换、真实签名/设备验签、部署或物理执行证据，均保留为 M5/M6。

最终 UI 源23文件及 SHA256 在 [source-freeze-v4.json](证据/ARCHIVE-INDEX.md#entry-e5f87e84d200bace34c9)，manifest本身 SHA256 `f7555b775045c267f82c73cb3d00886e7de58baa9ba126557b1938e87713e675`。v1/v2/v3为过程候选，均保留；只有v4用于最终交付，005前后逐文件无漂移。当前应用没有 device-protected Context 用法，DataStore 与 Room 均从默认 ApplicationContext 创建；备份规则只覆盖当前实际使用的 root/file/database/sharedpref/external 五域，保留 allowBackup=false，无 tools:ignore。静态核对见 [backup-storage-boundary.json](证据/ARCHIVE-INDEX.md#entry-3d324148d1962acf47d3)。官方 Android14 parser 支持 device_* 的兼容观察保留为证据，不据此扩大当前规则或降低 lint。

最终原始外层 argv/rc/stdout/stderr 在 `证据/M4/ui/interop-005-outer.command.json` 与 `.log`，内部 Gradle argv/rc/完整日志、逐套 XML、lint txt/html/xml、TLS/命令计数与清理回执在 [interop-005](证据/M4/links/interop-005/)。真实 fixture 只用本机隔离 PG schema、临时TLS CA/用户/host签名密钥及假设备，不是 G30 TEE 或 M2设备验签证明。主会话随后独立复验的结果由其总报告记录。

最终任务精确调用：

```sh
JAVA_HOME=/usr/lib/jvm/java-17-openjdk-amd64 python3 tools/testing/verify_android_links.py \
  --binary /tmp/km3-m3-transport-final-none/km3-server \
  --output docs/协作开发/主框架/证据/M4/links/interop-005 \
  --gradle-args --no-daemon --console=plain --max-workers=2 \
  :app:testDebugUnitTest :app:assembleDebug :app:assembleRelease \
  :app:assembleDebugAndroidTest :app:lintDebug
```

最终 [final-result.json](证据/M4/ui/final-result.json) 记录3个 APK的路径、大小与SHA256：

| APK | SHA256 |
| --- | --- |
| debug | `e2d1cf6f142ea4c82c9562c736e70df48e5f6da619ed0bd38e74cb8fe2e2b4d3` |
| minified release（unsigned） | `6d58514066d740fb2563dd6e75008bfafd60a62c8a46178c273db7f2369dfb21` |
| androidTest | `2205ee3eddf1fb45c9cc2bd9ea6d5a825d5b7487b4d24e8d92b48604c813094b` |

release DEX 不含独立未授权测试密钥 alias。lint 的5项警告为当前 Compose自定义检查与AGP API不兼容（部分Compose lint检查被工具跳过）、dataExtractionRules最低API提示、旧版fullBackupContent建议、kapt性能建议与缺少应用图标；保留完整报告，无新增屏蔽或版本升级。旧版API仍保持allowBackup=false，未为消除提示扩大备份规则。

## 交付与清理

正式代码只引用 app 内资源，无 `.oil-ui` 或浏览器假页依赖。证据保留在上述目录；未启动 UI 私有服务，无临时设备连接。独立只读源码复核已发现并推动关闭历史恢复、设备间记录/输入隔离等问题；没有独立视觉评审；实际画面证据留待 M5 G30 自查与评审，不能用 Compose 编译或 Preview 代替。
