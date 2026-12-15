# 本地静态 eth0 工具证据

范围仅本地工具、离线公开源码与 stub。未连接 ADB/SSH/socket，未现场预检/改属性/发广播；未读账号、Keystore 或计数器，未改 Android/业务/协议/服务端/旧 DHCP 测试工具。未接触 harness。

冻结工具 SHA256：`5a129fa58dad424f0c373473f8b00dbaebf6f9ddb24b323f541e90c7ebc76c46`。冻结测试 SHA256：`5972934378c1ce294ff08bd7515444ab3146ed70d010aec7669c5dd0b20e107b`。`tool-source.py` 是该工具的逐字节本地副本，非现场执行证据。

## 验证

实际命令：

```sh
PYTHONDONTWRITEBYTECODE=1 python3 -m unittest discover -s tools/tests -p test_g30_static_eth_contrast.py -v
```

最终 exit=0，`Ran 18 tests in 0.163s`、`OK`。覆盖默认 dry-run 禁止进程/listener/socket、CIDR与 DHCP 池排除、身份/APK漂移、现有属性非空、真实已保存 Ethernet 闲置格式/未知或使用中拒绝、两个写入/读回/固定包广播与恢复顺序、首写拒绝不补写/广播、第二写拒绝仅恢复自己的地址、应用广播失败仍恢复、无 Agent 不虚报地址就绪、observer异常仍恢复、外部值冲突不覆盖、恢复失败聚合 partial、写后核读超时重读归属、单次标记拒绝。

第一次 exit=1，17 tests 中9 failures/4 errors，完整输出 `test-initial-failure.log`。原因是本地 fixture 管理路由未排序、测试子目录重名，以及最初虚构的共享状态 fixture 与实际设备保存格式不同。已修正 fixture，改用真实离线 `g30-ethernet-text-diagnostic/commands.json` 验证 count/role/interface 格式，未以降低共享守卫规避失败。最终工具不执行全局 connectivity/tethering dump。

实际默认计划命令及 exact rc/stdout/stderr/起止时间见 `dry-run-receipt.json`；exit=0，mode=`LOCAL_DRY_RUN`。输入 `offline-input.json` **全部为测试 fixture，不是设备基线**；其中 `/offline/adb` 不存在且未被执行。计划 `dry-run/plan.json` 的 canonical SHA256 为 `c9b509f1cc02ae78ba573bb0c1ecfe03d145f23f9ee7d258c93c98fceabf56ca`，包含具体 argv、工具 source SHA 和恢复动作。现场输入改变后必须重新生成、记录并核对其精确 canonical plan SHA。

## 公开源码锚点与结论限制

- `../g30-vendor-example-analysis/service-static/code-RCService.smali:2695`：配置 link_mode 0/1/2；与状态广播枚举不同。本工具固定原0，不切换模式/模块供电。
- `code-RCService$17.smali:51` 起：内部模式0读取静态开关及五个配置；前缀固定24，netmask 实际进入 setDomains；399行起恢复 DHCP；529行附近可停止既有 eth0 tethering。
- `code-RCService$UpdateETHBroadcastReceiver.smali:44`、`:74`：不读取 extras，仅内部模式0进入配置。本工具广播固定包和 action，无 extras。
- `$17$1`/`$17$1$1`/`$17$1$1$1`：异步 disable/enable/updateConfiguration；`Broadcast completed` 不等于配置或地址就绪，因此分开记录并有界被动观察。

真实 APK 公开源码基线：versionCode46/versionName5.4.v2/SHA `a5d8c0ae06f5952a6af3b33f6b2b30b6b99924d436c7845677a7d5f93d052f7c`。工具不自行相信该历史值，现场由协调器将已审查值放入输入并逐次核对。shell 写权限、广播投递、真实以太网连通、恢复效果本轮均未验证。

内部 observer 的35秒硬中止依赖根协调器外部监督；Python 工具本身无法安全强杀任意回调。O_EXCL 标记在固定输出父目录约束下有效，协调器不得换父目录规避。恢复失败或不可达只可报告 partial，不能保证断连/断电后的物理回滚。管理DNS未测量，原DHCP/M5不因本地测试通过而验收。

没有后台进程、设备临时文件或安装项；只保留列出的本地源、MOCK计划、失败日志和说明用于审查。
