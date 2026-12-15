# M7 G30 P0 执行说明

当前阶段：仅本地准备。本文中的 `--execute` 命令都尚未执行；须先由主会话核对完整 P0 测试矩阵并给出 GO。没有新增用户问题或编号回执链。

执行入口：[m7_g30_field.py](../../../../../../tools/testing/m7_g30_field.py)。本地测试：[test_m7_g30_field.py](../../../../../../tools/tests/test_m7_g30_field.py)，输出见 [local-tests.log](local-tests.log)。离线 APK 核对见 [local-apk-check.json](local-apk-check.json)。

## 固定边界

- ADB 仅 `/home/zakiu/Android/Sdk/platform-tools/adb -H 127.0.0.1 -P 5037 -s 192.168.0.199:1234`，先确认已有本机 listener；不调用 connect、start-server、root、解锁或网络操作。
- 正式包只允许同证书 DEBUG `install -r`。固定产物 `~/km3-artifacts/M7/android/km3-console-p0-debug.apk`，SHA256 `4cc3f14edde6dacfec25f2a652aa4927df561625151de4a529e70548381aadea`；证书 SHA256 `9e76304b1179aefc9f81ad46dc8e4be1e7d05bab93c01b4312f5597f8605612b`。现场升级前重新拉取公开安装目录的单个 `base.apk`，核对旧 hash、同证书、同包名和 DEBUG 标志。公开 APK 临时核对副本自动删除。
- 不读取 App 私有文件、Keystore 或凭据；不清数据、不卸载正式包、不重新预置授权、不做异常修复。
- UI 仅 `shell -tt uiautomator dump /dev/tty`；原始 XML 仅存在进程内存，不保存、不打印、不散列、不在设备共享存储生成 dump。输出仅固定分类、路径 A/B、固定新鲜度与接收年龄、会话 UI、固定 mode 值和急停可用性。任何密码、可编辑或敏感界面仅输出 `SENSITIVE_OR_EDITABLE`，停止相关 UI 操作；外部覆盖层、乱码、重名或边界不明确都拒绝点击。旧程序此前的敏感界面观测不证明正式包异常，也不证明设备已解锁。
- 唯一导航目标是公开“状态”按钮；不进入控制、登录、设置或 DEBUG 页面。不发送普通控制或运动命令。
- 急停前须由板端协调者刚确认软件 mock、CAN DOWN、SYNC 关闭。唯一一次急停在 `~/km3-artifacts/M7/g30-field/estop-consumed.json` 以排他创建、fsync 方式先消耗预算。标记一旦存在绝不删除或重试；即使 tap/测量失败也不补按。
- 不全量 logcat、不清 logcat。仅新主进程 PID + `KM3_ESTOP_TRACE:I` + `*:S`，最多 64 行，接收字段严格限制为 16 位十六进制 `command_hash`/`device_hash`、`channel=DIRECT`、非负 `elapsed_ns`、`result=write_flush_success`。

## 执行顺序

所有命令在仓库 `/home/zakiu/km3` 下运行，主会话保存外层命令、rc 和助手 JSON 即可。助手默认 dry-run，无设备操作：

```sh
python3 tools/testing/m7_g30_field.py install
python3 tools/testing/m7_g30_field.py estop
```

1. **主会话完整矩阵 GO 后升级。**

```sh
python3 tools/testing/m7_g30_field.py install --execute
python3 tools/testing/m7_g30_field.py inspect --execute
```

升级不得带 `-d`、`-t`、卸载或清数据。证书/hash/包名不符则停止升级并记待办；正式包出现异常则保留现场，不修复。`inspect` 若输出敏感/未知/覆盖层分类，停止相关 UI 动作并继续其余独立工作，不尝试解锁或登录。

2. **P0-1：服务器协调者先预约并核对 300 秒自动启动，再停止服务器。只有确认停服后，G30 才重启 App。**

```sh
python3 tools/testing/m7_g30_field.py restart-app --execute
```

核对 `classification=PUBLIC_APP`、`path_a=true`、`freshness=FRESH`、接收年龄合理、`estop_enabled=true`；此处只观察急停按钮，绝不按。若当前不是状态页且界面完全公开，可只执行：

```sh
python3 tools/testing/m7_g30_field.py status --execute
```

服务器协调者随后启动服务器，核对 readyz=200、设备在线；G30 重读公开状态，观察会话 UI 恢复。服务端确认所有恢复项后取消 300 秒预约。全程不改变 G30 WiFi 或网络：

```sh
python3 tools/testing/m7_g30_field.py inspect --execute
```

3. **P0-2/P0-4 合并一次急停。** 主会话确认升级和 P0-1 已完成、板端协调者确认当前 mock/CAN DOWN/SYNC 关闭，再执行唯一一次：

```sh
python3 tools/testing/m7_g30_field.py estop --execute --board-mock-can-down-ready
```

助手先记录当前 PID 的已存在固定 tag 测量，消耗全局预算，再按公开且启用的页首急停一次。仅报告本次新增 command hash 的写出测量；`elapsed_ns / 1000000` 为按下到写出毫秒，包含 App 实际完成的签名和持久化。单次现场测量不替代 JVM epoch 切换覆盖，也不证明现场一定经历两次 TEE 签名。后续由板端协调者重启 RT 两次验证锁存保持，再用 root 本地清除工具清除，核对 mock/FIFO90/CPU4–7/CAN TX=0；G30 只重读状态，不再点击急停。测量丢失只记待办，绝不补按。

4. **P0 完成后清理测试包。** 只卸载测试包：

```sh
python3 tools/testing/m7_g30_field.py uninstall-test --execute
python3 tools/testing/m7_g30_field.py inspect --execute
```

本助手不协调服务器停服、回滚预约、板端状态或 RT 重启；这些由主会话与对应协调者执行并独立复核。任何 helper 输出仅证明对应动作/公开 UI 事实，不自动提升为整体验收通过。

修订记录 2026-11-09：新增本地准备入口、内存脱敏、同证书升级守卫与唯一急停预算；尚未进行 G30 实机操作。
