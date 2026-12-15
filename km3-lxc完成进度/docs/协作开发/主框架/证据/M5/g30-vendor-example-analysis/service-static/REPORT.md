# G30 rcservice 公开 APK 离线分析（2026-11-06）

范围：仅获取当前 G30 已安装的 `com.skydroid.rcservice` 公开系统 APK，使用主机既有 Android `apkanalyzer` 输出 manifest 和有限网络相关类的 smali。未执行 APK/vendor code；未安装工具或 App；未启动/重启服务，未广播、改属性、改网络、申请网络、发 ping、抓包或读取 App 私有文件。源码及中央台账未修改。获取完成后没有再次访问遥控器。

## APK 与原始回执

- `pm path`：`/system/app/rcserivce/rcserivce.apk`（单 APK，无 split 返回）。
- package：`com.skydroid.rcservice`，versionCode `46`，versionName `5.4.v2`。
- 218891 bytes；远端 `sha256sum` 与本地 SHA256 一致：`a5d8c0ae06f5952a6af3b33f6b2b30b6b99924d436c7845677a7d5f93d052f7c`。
- `receipts.json`：所有实际 ADB argv、rc、起止 UTC；每步独立 `.stdout` / `.stderr`；`apk-identity.json` 记录双侧 hash。
- 使用既有 5037 listener，逐步检查 listener 后显式 `adb -s 192.168.0.199:1234`；get-state 与五项身份核验均 rc=0 且符合父任务指定值。
- `offline-receipts.json`：有限 manifest/DEX/resource 分析的 exact argv、rc、UTC。24 个已记录主要离线分析命令均 rc=0。工具帮助探测 `apkanalyzer dex code --help` 返回 rc=1 并列出了参数（help 不是已识别选项）；未影响实际 dex code 导出。
- 未独立读取远端 symlink/canonical-path metadata：白名单没有 readlink/stat，仅使用 `pm path` 给出的系统 APK 路径；无权限绕过。

## 已从实现确认的模式映射

`code-RCService.smali:2695` 的 `updateLinkMode()` 使用 `RCSDKUtils.getProperty` 读取 `persist.rc_service.link_mode`，默认字符串 `0`。`RCSDKUtils.getProperty` 实现使用 Android `SystemProperties.get`，不是 App 私有 preference。

| 配置属性 | 结果状态 | 内部有效 link_mode |
| --- | --- | --- |
| 0 | P401D；同一实现中文日志明确称“无线模式” | 0 |
| 1 且 isGPIO21High=false | NETWORK；同一实现日志称“光纤模式” | 1 |
| 1 且 isGPIO21High=true | NETWORK_DISCONNECT；日志称“光纤模式-光纤断开” | 0 |
| 2 | NETWORK（不等待 fiber GPIO，字段名也明确 FORCED_NETWORK） | 1 |
| 其他数值 | P401D | 0 |

`checkGPIO21()`（`code-RCService.smali:907` 起）读取 `/sys/bus/platform/devices/soc:gpio-ctl/fiber_status`，把文本 `1` 解释为 High。这里只分析代码，未读取当前 GPIO。此处无统一字符串 default；空值/读取失败不能自行解释为 GPIO=0。

**状态广播与配置属性不能共用枚举：** `code-RCService$7$1.smali:38` 的 `run()` 实际构造 action `com.skydroid.rcservice.link_mode_state`，extra `link_mode`：P401D=0、NETWORK=1、NETWORK_DISCONNECT=2，再 `sendBroadcastAsUser(..., UserHandle.ALL)`。`code-RCService$7.smali:35` 线程每 1000ms 投递该发送逻辑。配置属性的 2 是强制 NETWORK；广播的 2 是 NETWORK_DISCONNECT。这是具体分支证据，不只是字符串/枚举名称。

## DHCP 与静态地址实现

`configETH()` 进入 `code-RCService$17.smali:51` 的 `run()`：

- **内部有效 link_mode=1（光纤 NETWORK）**：配置 `IpAssignment.STATIC`；IP 读取 `persist.rc_service.fiber_mode_ip`，默认 `192.168.144.11`，空/非法值回默认；`LinkAddress` 前缀固定 24。此分支没有设置 gateway/DNS。
- **内部有效 link_mode=0（无线/光纤断开）**：读取 `persist.rc_service.is_eth_static_open`，默认 `0`；仅等于 `1` 时取 `is_eth_static_address/gateway/netmask/dns1/dns2` 配静态地址，否则明确配置 `IpAssignment.DHCP`、ProxySettings.NONE、清空 StaticIpConfiguration（同文件 399 行起）。代码虽读取 netmask 属性，构建 LinkAddress 仍传固定前缀 24。
- 后续 `code-RCService$17$1.smali` → `$17$1$1.smali` → `$17$1$1$1.smali:43` 对 `eth0` 调用 disableInterface、enableInterface、updateConfiguration，实际将上述 IpConfiguration 交给 EthernetManager。
- 同一 `$17.run()` 在 eth0 已出现在 `TetheringManager.getTetheredIfaces()` 时明确调用 `stopTethering(5)`（529 行）再配置。这个以太网配置路径是向 Android 配置 DHCP **客户端**或静态地址，不是开启 DHCP 服务向对端发租约。

结论边界：这证明本 APK 的所分析以太网配置路径如何处理 DHCP/静态；不能扩展成“整个固件/所有原生 asset 永远没有 DHCP server”。APK 还包含未运行、未逆向的 assets/daemon、data_stream、net_dev_demo。它们没有被提取执行。不能用本 APK 静态默认值代替设备此刻实际模式，也不能据此断言现有零租约的唯一原因。

## 只读诊断候选与配置入口

可以向父任务建议下一次**单独授权**的精确只读属性：

- `persist.rc_service.link_mode`：当前配置选择，0/1/2 语义见上。
- `persist.rc_service.is_eth_static_open`：mode=0 时是否静态，默认 0。
- `persist.rc_service.fiber_mode_ip`：mode=1 的静态地址覆盖，默认 .11。
- 其余 `persist.rc_service.is_eth_static_{address,gateway,netmask,dns1,dns2}` 均默认空字符串（$17:191–221），仅在 static_open=1 有解释价值。完整名称见上面“DHCP 与静态地址实现”及原始 smali。

这些新发现属性本任务均**未读取**。它们可减少远端诊断的不确定性；不需要调用 SDK、启动 App 或改配置。

`RCService.onBind()`（code-RCService.smali:2882）仅返回 `new android.os.Binder`，未暴露此处可见的查询协议。`com.skydroid.rcservice.update_link_mode` / `com.skydroid.rcservice.update_eth` 由动态注册的对应 receiver 处理，会进入配置更新路径，不是只读查询；本任务未发送任何广播。

- 两个 receiver 的 `onReceive` 均不读取 Intent 内容，因此 expected extras=none：`code-RCService$UpdateLinkModeBroadcastReceiver.smali:44`、`code-RCService$UpdateETHBroadcastReceiver.smali:44`。
- update_link_mode receiver 保存当前 state 到 sendState，再调用 `startChangeLinkModeTaskIfNeed(false)`；该方法重新读取配置属性，按变更决定 configETH，无需重新创建 RCService。别名可在 `code-RCService.smali:527`（access$2000）与 :780（access$4000）验证。因此“属性更新后通过此 action 触发已有服务重配”存在明确代码路径；不代表广播投递或属性写入已获现场验证。
- update_eth receiver 调 `updateIsETHStaticOpen()`，读取内部有效 link_mode，仅在 0 时调用 configETH(0,null)，在 1 时直接返回（对应 receiver 文件 :74）。
- 注册点 `code-RCService.smali:3037` / :3090 使用 `registerReceiver(receiver, filter)` 两参 overload，未提供 receiver permission 参数。Manifest 无自定义 `<permission>` 和组件 `android:permission`。这不能证明 Android 实际广播投递、ADB 可写属性或 SELinux 放行；APK 不包含系统 property context 权限结论。

**服务启动具有配置副作用：** `RCService.onCreate()` 在 G30 分支将 `persist.rc_service.link_mode` 写成 `0`（code-RCService.smali:2922 起）。因此不应为了查询而启动/重启它。

## Manifest / 配置 UI

`manifest.stdout`：sharedUserId=`android.uid.system`，min/target SDK 32；声明网络状态、INTERNET、外存读写、开机接收、忽略电池优化权限。导出组件：

- `com.skydroid.rcservice.RCService`（enabled，exported，directBootAware）。
- `com.skydroid.rcservice.BootBroadcastReceiver`（BOOT_COMPLETED/PRE_BOOT_COMPLETED）。
- `com.skydroid.rcservice.FiberStatusChangeReceiver`。

没有 `<activity>`，因此此安装 APK 无 manifest 可启动的设置 UI。DEX 中有未在 manifest 注册的 MainActivity；不能把类存在当成可用入口。resource string names 仅 `app_name`，没有网络设置文案。有限已分析代码未证明某个外部 companion 设置 Activity 的精确组件名；保持未知，不扫描/启动其他包。

## 交付与清理

仅本 service-static 目录新增：未修改 APK 副本、公开 manifest、有限 smali、回执、acquire.py 与本报告。目录 0700，全部文件 0600。没有外部发布 APK，没有远端临时文件，没有 adb server 变更，没有后台分析进程。保留本地副本与证据用于父任务审阅；未触碰其他业务更改。
