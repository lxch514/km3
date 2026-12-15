# M0 板端 NetworkManager 恢复完成

目标：`root@192.168.0.246`，BatchMode 密钥 SSH。维护时间：2026-11-06 02:49:58–02:50:59 UTC。

## 结果

- `NetworkManager.service`：恢复前 inactive/dead/enabled，恢复后 active/running/enabled。
- eth0 保持 `192.168.0.246/23`，NM connected；DHCP 服务器/网关 `192.168.1.1`，新租约 259200 秒，expiry=1794192599。
- eth0 DHCP 默认路由 metric100；usb0 原默认路由 metric101；原 WiFi profile 自动激活，wlan0=`192.168.1.33/23`、默认路由 metric600，均未抢占 eth0 首选路由。
- 原 eth1 profile 自动激活，实际地址 `192.168.144.10/24`，`never-default=yes`，没有 eth1 默认路由。原 profile 未修改，后续 M5 迁移到用户已拍板的独立网段。
- CAN0/1 仍 DOWN；四个 KM3 服务仍 inactive/disabled。dnsmasq 仍 active/enabled，未修改其配置或重启服务。
- 连续 ping：60 packets transmitted、60 received、0% packet loss，time 60413ms，退出码 0。
- systemd-run SSH 返回 0；瞬态 unit `Result=success`、`ExecMainStatus=0`。恢复后首个 SSH/NM active 采样为约 0.9 秒，后续约 60 秒采样均 SSH rc=0/NM active；未出现 SSH 失联或触及 5 分钟门限。
- 恢复前后 12 个可比较原有配置文件 SHA256 全部一致，包括 eth0/eth1/WiFi profile、netplan、NM 主配置和 dnsmasq.d 文件。NM 新增两个 `/run` runtime profile，详见 `hash-comparison.json`。

## 变更、备份与原始命令

唯一主动维护命令：

```sh
systemd-run --unit=km3-m0-networkmanager-20261106t024958z \
  --description="KM3 M0 authorized NetworkManager recovery" \
  /bin/systemctl enable --now NetworkManager
```

先以只读方式核对 `/etc/NetworkManager/system-connections/`，发现 eth0 profile 实际位于 `/run/NetworkManager/system-connections/Wired connection 1.nmconnection`，绑定 eth0、`ipv4.method=auto`。netplan renderer 为 NetworkManager。预检发现旧 eth1 autoconnect profile 与用户附件所记 G30 云卓网段重叠，曾暂缓执行并报告主会话。主会话核准直接恢复 NM、保留旧 profile，后续 M5 按既定方案迁移，因此继续执行；没有向用户重复要求批准已授权恢复。

写前在板端 `/data` 创建唯一目录并备份配置，未覆盖原文件。备份包含 NetworkManager 配置、已有 runtime connection、netplan、dnsmasq 配置及既有 NM systemd 链接；配置秘密始终留板，未复制到本机：

```text
/data/km3-maintenance/networkmanager-20261106T024958Z/configuration-before.tar.gz
SHA256 567215a0b5d7f6cc26438244031f18383d88d1c657a42963e148f7220ad3fcb0
目录 mode0700，归档 mode0600
```

原始命令、完整脚本 stdin、完整 stdout/stderr、SSH 和内部命令退出码见：

- `preflight.py` / `preflight.log`：只读配置 hash、白名单字段、地址/路由、服务状态；退出码 0。
- `eth1-conflict.log`：旧 eth1 profile、netplan、carrier/speed、地址/路由/邻居；退出码 0。
- `autoconnect-default.log`：通过板端 libnm 的进程内对象确认 autoconnect 默认 True；退出码 0。
- `restore.py` / `restore.log`：备份、恢复、逐次 SSH、最终 nmcli/DHCP/状态/hash；脚本退出码 0，所有列出的 SSH 和内部命令退出码 0。
- `ping.log`：从开发机启动的连续 ping 完整输出，退出码 0。
- `hash-comparison.json`：恢复前后 SHA256 对比。

开始时另有一次未落盘的初始只读 SSH 检查（退出码 0），字段随后由 preflight 脚本重新采集留档；上述文件不声称包含该初次工具调用的原始逐字输出。没有执行失败或维护重试；预检暂缓及核准继续过程已如实保留在报告中。

## 边界、遗留与清理

未测试重启，不能据此宣称重启恢复验收完成。未实施 M5 eth1 独立网段与 dnsmasq DHCP 变更。NetworkManager 恢复会自动激活原 eth1 和 WiFi profile，已记录实测地址及路由；没有删除、改名、覆盖或修改这些 profile。

只新增本证据子目录及板端 `/data` 私密备份，唯一服务操作为用户授权的 NM 恢复。未开 CAN/RS485、未发帧、未启动其他 KM3 服务、未读取私钥、未读取/遍历/修改 harness/、无 commit/push。连续 ping 已终止并正常退出；本地无遗留后台进程，板端备份刻意保留，systemd 瞬态任务已成功结束。

请求路由：laborer / gpt-6.1-sol / medium；实际 resolved model、effort、last_token_usage.input_tokens 未提供，均 unknown；未把配置宣称为运行证明。
