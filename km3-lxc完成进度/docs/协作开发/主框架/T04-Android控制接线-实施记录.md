# T04 Android 控制接线实施记录

状态：实现草稿，未完成编译与离线验收，不能作为可交付 APK 或实机闭环。

## 改动清单与设计

- 新增 android/app/src/main/java/com/km3/console/ui/RemoteControlViewModel.kt，复用统一 Repository，将遥控最新设定、停止与真实反馈接入六路入口。
- 修改 video/VideoActivity.kt、VideoScreen.kt：Hilt 入口、状态订阅、遥控与页面生命周期接线；保留页面布局和设定编辑。
- 修改 security/ControlAuthorization.kt、data/DefaultConsoleRepository.kt、ConsoleContracts.kt：复合授权统一撤销、明确台架直连入口，不伪造服务器设备授权。
- 修改 video/AlignmentStore.kt、ui/overlay/ConsoleTopBar.kt：恢复已批准的台架授权持久键及三秒隐藏手势，不新增可见按钮。
- 修改 rc/RcDecoder.kt、RcSource.kt：稳定两档变化生成 R1/R2 toggle 和 CH8 停止事件，断开后重建基线，无效通道不提供运动采样。
- 修改 link/DeviceLink.kt：已批准台架模式下无以太网时选择 Wi-Fi，仍使用该连接 Network 的 socket，不改变进程全局路由。

命令：thruster.set_output 使用现有百分比域；climb.set_velocity 只在设备声明 speed_rpm 能力时提交 RPM；motion.stop 使用独立协程。每目标最多两条在途，ACK 后才允许下一条新授权；采样失效350ms撤销，200ms刷新、500ms截止为本轮待验证值。每个新请求具有新签名与票据，不更改旧截止时间。

## 验证命令与真实输出

本地使用指定镜像构建目录同步文件并调用 gradlew.bat，未进入 Gradle 编译：

```text
scp: open local .../console/rc/RcDecoder.kt: No such file or directory
scp: open local .../console/rc/RcSource.kt: No such file or directory
scp: open local .../console/ui/overlay/ConsoleTopBar.kt: No such file or directory
The term '.../android/gradlew.bat' is not recognized as a name of a cmdlet
```

原因：被提供的完整构建目录实际缺少对应目录和 Windows wrapper。没有通过的测试、没有新 APK、没有安装或实物动作。

## 未完成、问题及最没把握之处

1. 额度收口停止实现，须先建立完整一致的 Android 构建源，编译与相关单测通过后才能继续验收。
2. 未补本轮纯 Kotlin 控制状态机测试；既有 RcDecoder 测试对旧高档触发语义的断言需要对照新两档切换要求核验。
3. 在途接替与设备端 superseded 票据的协同、抱闸启动超过500ms时连续新授权，尚未验证。
4. 真实反馈字段、新鲜度、设备重启、授权持久化撤销，以及 SDK 永不回调场景需要故障测试。SDK无回调后不会无界投新请求，控制层独立失效；本轮未实现SDK会话的自动恢复。
5. 机身抬降遵用户后续指示未接物理动作，已有参数编辑仍保留；本地估算不用于本包动作。
6. 控制初次建链、失败提示可见性、换设备/视频关闭独立性均未完成实机验证。

最没把握：新 ViewModel 与当前 Kotlin/Compose/Repository 的整套编译及异步票据行为，当前没有验证证据。后续必须先离线验收，禁止直接启动控制作为试错。

## 收口撤回

按独立验收要求，本包未验证的 Android 正式源码改动已全部逆向撤回，新增 ViewModel 已从活动源码移除。待审源码及补丁保存在 build/t04-final-review/android-control/，不含密钥。本包没有可安装产物，当前界面和控制行为保留本轮起点。后续先建立完整构建环境并检查补丁，再继续实施与测试。
