已在新的隔离副本中，用现有默认调试签名配置构建并冻结可供后续部署审查的 APK。本次没有应用补丁、安装或接触设备。

隔离源码目录为 `/tmp/km3-estop-ui-fix001-eligible-fol8k0gf`。输入来自已通过测试的副本，逐项核对 78 项输入（原 77 项加新增回归测试）；`eligible-before-78-inputs.json`、`source-prebuild-verification.json` 和 `eligible-after-78-inputs.json` 记录构建前后完整 SHA/链接。路由 SHA 为 `3f9e03150cfb0805cba183f02bf6ebff41a35b0f45ef9f4ced9bcb4d34b497a3`，未改任何源码或构建配置。

`:app:signingReport` rc=0，debug 和 debugAndroidTest 均报告参考证书 SHA-256 `9e76304b1179aefc9f81ad46dc8e4be1e7d05bab93c01b4312f5597f8605612b`，证书核对后才构建。普通 Gradle 使用现有默认 key 原位签名；没有直接读取、复制、导出、创建、导入或替换私钥，没有配置新的 signer。HOME/CODEX_HOME 未修改，ANDROID_USER_HOME/ANDROID_PREFS_ROOT/JVM user.home 隔离覆盖已清除；`--gradle-user-home` 指向新隔离目录中的公开缓存副本，构建全程 `--offline --no-daemon --no-build-cache`。

`:app:assembleDebug :app:assembleDebugAndroidTest` rc=0，79 个任务全部执行，耗时 81.302 秒；准确 argv、环境、rc、日志 SHA 见 `eligible-debug-apks-command.json`，完整日志见 `eligible-debug-apks.log`。本轮未重跑 JVM 测试：根会话已接受原 121 项的 green 结果，而本轮全部 78 项输入与该测试源码完全一致，引用及哈希见 `accepted-validation-reference.json`。

已将构建输出复制到独立只读文件（模式 0444，inode 与构建输出不同），并对这些冻结副本执行 `apksigner verify --print-certs`、AAPT 元数据和 ZIP CRC 检查：

| 冻结文件 | SHA-256 | 字节 |
| --- | --- | ---: |
| `/tmp/km3-estop-ui-fix001-eligible-fol8k0gf/artifacts/app-debug.apk` | `2d3560d2bf731a68e374672aa0eaa0199b8e1e76df823860aea0a461c5142bc0` | 20065469 |
| `/tmp/km3-estop-ui-fix001-eligible-fol8k0gf/artifacts/app-debug-androidTest.apk` | `844c38e047f468a8e84e0f7cd4ef91089e32283d7a98e9f962e563a13db252e4` | 1075835 |

两个 APK 的公开证书均与上述参考证书相同。主包 `com.km3.console`，versionCode=1，与旧冻结参考主 APK 一致；测试包 `com.km3.console.test`，instrumentation targetPackage 为 `com.km3.console`，测试 APK 与原冻结参考测试 APK 字节完全相同。测试 APK 本身省略 versionCode/versionName，与原参考一致；验证脚本最初错误假定这些字段非空，已仅修正脚本解析并保留初次 rc=1 证据，修正后验证 rc=0，未因此改源码或 APK。细节见 `artifacts.json`、`test-apk-manifest.json`、`artifact-verification-command.json` 和初次失败记录。

这证明本地证书、包名、版本与参考件兼容；没有实际安装或运行 instrumentation，部署资格仍由根会话后续验收决定。本次构建的主 APK 是新的修复产物，不是先前异证书编译证据；先前两个 APK、75 个证据文件、总索引、旧 summary/report 均保持原字节。

最终 UTC 17:56:39 检查确认：当前工程原 77 项源码输入及两个当前工作区 APK 未变；先前 75 个证据文件、索引和异证书 APK 未变；本轮 78 项源码构建后未变，见 `final-boundary-check.json`。原 f3059b38… / 844c38e0… 冻结参考件只读检查通过。没有 ADB、SSH、网络夹具、正式 G30 命令签名、硬件操作、安装、部署、当前树补丁应用或 harness 访问。

清理状态：没有匹配此隔离目录的 Java 构建进程；保留新隔离源码、公开缓存及只读产物供根会话复核。没有删除旧隔离目录、其他临时文件或工作区文件，也没有把 APK 或私钥复制进文档目录。
